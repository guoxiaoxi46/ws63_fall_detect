import base64
import json
import os
import socket
import threading
import uuid
from flask import Flask, request, jsonify
from openai import OpenAI

app = Flask(__name__)

IMAGES_DIR = os.path.join(os.path.dirname(__file__), "images")
os.makedirs(IMAGES_DIR, exist_ok=True)

# === Qwen-VL 配置 ===
QWEN_API_KEY  = os.environ.get("DASHSCOPE_API_KEY",
                "sk-ws-H.RXYMPEP.B3sd.MEUCICLFCTQW4Zb1m-zU7ohp5CQJof38ZKf5LKMjEkUFWX0zAiEAgWi2Ewez9tMxdhoiJMtgCm3fD3lzzRMYJYs3ItNT8Q4")
QWEN_MODEL    = os.environ.get("QWEN_MODEL", "qwen-vl-max")
QWEN_ENDPOINT = "https://dashscope.aliyuncs.com/compatible-mode/v1"

client = OpenAI(api_key=QWEN_API_KEY, base_url=QWEN_ENDPOINT)

# Fall detection prompt - returns structured JSON
FALL_PROMPT = """你是专业的跌倒检测 AI。请分析这张摄像头画面，判断画面中的人是否处于跌倒/摔倒/意外倒地的状态。

请严格按以下 JSON 格式回复，不要有任何额外文字：
{
  "fall": true 或 false,
  "confidence": 0.0 到 1.0 之间的浮点数,
  "reason": "简短中文说明判断依据（15字以内）"
}

判断标准：
- 跌倒：人躺在地上、趴在地上、摔倒后未起身、明显失去平衡倒地
- 非跌倒：正常站立、坐着、行走、弯腰捡东西、蹲下、躺床上/沙发上休息

注意区分"跌倒"和"弯腰/蹲下"——弯腰捡东西躯干前倾但脚仍站立，不算跌倒。"""


# === UDP 自动发现 ===
DISCOVER_PORT = 5001

def udp_discover_server():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("", DISCOVER_PORT))
    print(f"[Discover] Listening on UDP :{DISCOVER_PORT}")
    while True:
        data, addr = sock.recvfrom(1024)
        if data.decode(errors="ignore").strip() == "WHO_IS_SERVER":
            my_ip = socket.gethostbyname(socket.gethostname())
            sock.sendto(my_ip.encode(), addr)
            print(f"[Discover] Replied {my_ip} to {addr}")


# === Qwen-VL 调用 ===
def call_qwen_vl(img_bytes: bytes, prompt: str) -> dict:
    """调用 Qwen-VL 分析图片，返回 dict: fall, confidence, reason"""
    b64 = base64.b64encode(img_bytes).decode()
    data_uri = f"data:image/jpeg;base64,{b64}"

    try:
        resp = client.chat.completions.create(
            model=QWEN_MODEL,
            messages=[
                {
                    "role": "user",
                    "content": [
                        {"type": "image_url", "image_url": {"url": data_uri}},
                        {"type": "text",      "text": prompt},
                    ],
                }
            ],
            max_tokens=256,
            temperature=0.1,
        )

        text = resp.choices[0].message.content.strip()
        print(f"[AI] Raw: {text}", flush=True)

        # 提取 JSON（处理可能被 markdown 包裹的情况）
        if "```" in text:
            text = text.split("```")[1]
            if text.startswith("json"):
                text = text[4:]
        text = text.strip()

        result = json.loads(text)
        return {
            "fall":       bool(result.get("fall", False)),
            "confidence": round(float(result.get("confidence", 0.0)), 3),
            "reason":     str(result.get("reason", "")),
        }

    except json.JSONDecodeError:
        print(f"[AI] JSON parse failed, raw={text}", flush=True)
        return {"fall": False, "confidence": 0.0, "reason": f"AI 返回格式异常"}

    except Exception as e:
        print(f"[AI] API error: {e}", flush=True)
        return {"fall": False, "confidence": 0.0, "reason": f"AI 调用失败: {e}"}


# === 图片服务 ===
@app.route("/images/<path:filename>")
def serve_image(filename):
    filepath = os.path.join(IMAGES_DIR, filename)
    if not os.path.exists(filepath):
        return "Not Found", 404

    with open(filepath, 'rb') as f:
        data = f.read()

    file_hash = sum(data) % (2**32)
    print(f"[SERVE] {filename}: {len(data)} bytes, hash={file_hash}", flush=True)

    resp = app.response_class(response=data, status=200, mimetype='image/jpeg')
    resp.headers["Cache-Control"] = "no-store, no-cache, must-revalidate, max-age=0"
    resp.headers["Pragma"]        = "no-cache"
    resp.headers["Expires"]       = "0"
    resp.headers["X-Image-File"]  = filename
    resp.headers["X-Image-Hash"]  = str(file_hash)
    return resp


# === 跌倒检测接口 ===
@app.route("/api/fall-detect", methods=["POST"])
def detect():
    raw = request.get_data()
    print(f"[API] Raw body: {len(raw)} bytes", flush=True)

    data = json.loads(raw)
    img_b64 = data.get("image", "")
    if not img_b64:
        return jsonify({"error": "missing image"}), 400

    img_bytes = base64.b64decode(img_b64)
    checksum = sum(img_bytes) % (2**32)
    print(f"[API] Decoded: {len(img_bytes)} bytes, checksum={checksum}", flush=True)

    # 保存图片
    filename = f"{uuid.uuid4().hex}.jpg"
    filepath = os.path.join(IMAGES_DIR, filename)
    with open(filepath, 'wb') as f:
        f.write(img_bytes)
    file_size = os.path.getsize(filepath)
    print(f"[API] Saved: {filename} ({file_size} bytes)", flush=True)

    my_ip = socket.gethostbyname(socket.gethostname())
    image_url = f"http://{my_ip}:5000/images/{filename}"

    # 调用 Qwen-VL 分析
    result = call_qwen_vl(img_bytes, FALL_PROMPT)

    print(f"[AI] fall={result['fall']} conf={result['confidence']} | {result['reason']}", flush=True)

    return jsonify({
        "fall":       result["fall"],
        "confidence": result["confidence"],
        "detail":     result["reason"],
        "image_url":  image_url,
        "img_file":   filename,
    })


if __name__ == "__main__":
    threading.Thread(target=udp_discover_server, daemon=True).start()
    print(f"[Server] Qwen-VL model: {QWEN_MODEL}")
    print(f"[Server] http://0.0.0.0:5000/api/fall-detect")
    app.run(host="0.0.0.0", port=5000)
