#include <WiFi.h>
#include <WiFiUdp.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "esp_camera.h"
#include "ESP32_OV5640_AF.h"

// === WiFi 配置 ===
const char* WIFI_SSID = "dianjixiaozi";
const char* WIFI_PASS = "66666666";

// === MQTT 配置 (EMQX) ===
const char* MQTT_SERVER = "h13f6185.ala.cn-hangzhou.emqxsl.cn";
const int   MQTT_PORT   = 8883;  // MQTT over TLS
const char* MQTT_USER   = "111222qy";
const char* MQTT_PASS   = "huang19771128";
const char* MQTT_CLIENT = "esp32cam_fall_001";

const char* TOPIC_FALL_ALERT  = "fall/alert";
const char* TOPIC_FALL_REPORT = "fall/report";

// === AI 跌倒检测服务配置 ===
char     AI_SERVER_HOST[16] = "";   // 运行时自动填充
const int   AI_SERVER_PORT = 5000;
const char* AI_SERVER_PATH = "/api/fall-detect";
const int   DISCOVER_PORT  = 5001; // UDP 广播端口
const char* FALLBACK_IP    = "10.81.158.47";  // UDP 失败时的兜底 IP

// === ESP32-CAM AI-THINKER 引脚定义 ===
#define PWDN_GPIO_NUM  32
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM  0
#define SIOD_GPIO_NUM  26
#define SIOC_GPIO_NUM  27
#define Y9_GPIO_NUM    35
#define Y8_GPIO_NUM    34
#define Y7_GPIO_NUM    39
#define Y6_GPIO_NUM    36
#define Y5_GPIO_NUM    21
#define Y4_GPIO_NUM    19
#define Y3_GPIO_NUM    18
#define Y2_GPIO_NUM    5
#define VSYNC_GPIO_NUM 25
#define HREF_GPIO_NUM  23
#define PCLK_GPIO_NUM  22

OV5640 ov5640 = OV5640();

WiFiClientSecure mqttWifiClient;
PubSubClient     mqttClient(mqttWifiClient);

volatile bool fallPending = false;
char srcDeviceId[32] = "";
char srcMac[20]      = "";

// ============================================================
// WiFi 连接
// ============================================================
void setupWiFi() {
    Serial.printf("[WiFi] Connecting to %s", WIFI_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASS);

    int retry = 0;
    while (WiFi.status() != WL_CONNECTED && retry < 40) {
        delay(500);
        Serial.print(".");
        retry++;
    }

    if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("\n[WiFi] Connected, IP: %s\n",
                      WiFi.localIP().toString().c_str());
    } else {
        Serial.println("\n[WiFi] Connection failed, will retry in loop");
    }
}

// ============================================================
// UDP 自动发现 AI 服务
// ============================================================
bool discoverServer() {
    WiFiUDP udp;
    if (!udp.begin(DISCOVER_PORT)) {
        Serial.println("[Discover] UDP begin failed");
        return false;
    }

    // 广播 "WHO_IS_SERVER"
    IPAddress broadcast = WiFi.localIP();
    broadcast[3] = 255;  // 同网段广播

    Serial.printf("[Discover] Broadcasting to %s:%d\n",
                  broadcast.toString().c_str(), DISCOVER_PORT);

    udp.beginPacket(broadcast, DISCOVER_PORT);
    udp.print("WHO_IS_SERVER");
    udp.endPacket();

    // 等待回复（最多 3 秒）
    unsigned long t0 = millis();
    while (millis() - t0 < 3000) {
        int size = udp.parsePacket();
        if (size > 0) {
            char buf[16] = {0};
            udp.read(buf, sizeof(buf) - 1);
            udp.stop();
            strcpy(AI_SERVER_HOST, buf);
            Serial.printf("[Discover] Server found: %s\n", AI_SERVER_HOST);
            return true;
        }
        delay(10);
    }

    udp.stop();
    Serial.println("[Discover] Server not found");
    return false;
}

// ============================================================
// MQTT
// ============================================================
void mqttCallback(char* topic, byte* payload, unsigned int length);
void setupMQTT() {
    mqttWifiClient.setInsecure();  // 跳过证书验证（开发阶段）
    mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
    mqttClient.setBufferSize(1024);
    mqttClient.setCallback(mqttCallback);
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
    Serial.printf("[MQTT] Received on %s\n", topic);
    if (strcmp(topic, TOPIC_FALL_ALERT) != 0) return;

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, payload, length);
    if (err) {
        Serial.printf("[MQTT] JSON parse error: %s\n", err.c_str());
        return;
    }

    const char* event = doc["event"] | "";
    if (strcmp(event, "fall") == 0) {
        strncpy(srcDeviceId, doc["device_id"] | "", sizeof(srcDeviceId) - 1);
        strncpy(srcMac, doc["mac"] | "", sizeof(srcMac) - 1);
        fallPending = true;
        Serial.printf("[MQTT] Fall alert from %s (%s)\n", srcDeviceId, srcMac);
    }
}

void reconnectMQTT() {
    if (mqttClient.connected()) return;

    Serial.println("[MQTT] Connecting...");
    if (mqttClient.connect(MQTT_CLIENT, MQTT_USER, MQTT_PASS)) {
        Serial.println("[MQTT] Connected");
        mqttClient.subscribe(TOPIC_FALL_ALERT);
        Serial.printf("[MQTT] Subscribed to %s\n", TOPIC_FALL_ALERT);
    } else {
        Serial.printf("[MQTT] Failed, rc=%d\n", mqttClient.state());
        delay(2000);
    }
}

// ============================================================
// Base64 编码
// ============================================================
String encodeBase64(const uint8_t* data, size_t len) {
    static const char T[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    // 计算原始数据的简单校验和用于诊断
    uint32_t checksum = 0;
    for (size_t i = 0; i < len; i++) checksum += data[i];
    Serial.printf("[CAM] JPEG checksum=%u first4=%02x%02x%02x%02x\n",
                  checksum, data[0], data[1], data[2], data[3]);
    size_t outLen = 4 * ((len + 2) / 3);
    String result;
    result.reserve(outLen);

    size_t i = 0;
    while (i + 2 < len) {
        result += T[(data[i] >> 2) & 0x3F];
        result += T[((data[i] & 0x03) << 4) | ((data[i+1] >> 4) & 0x0F)];
        result += T[((data[i+1] & 0x0F) << 2) | ((data[i+2] >> 6) & 0x03)];
        result += T[data[i+2] & 0x3F];
        i += 3;
    }
    if (i < len) {
        result += T[(data[i] >> 2) & 0x3F];
        if (i + 1 < len) {
            result += T[((data[i] & 0x03) << 4) | ((data[i+1] >> 4) & 0x0F)];
            result += T[(data[i+1] & 0x0F) << 2];
        } else {
            result += T[(data[i] & 0x03) << 4];
            result += '=';
        }
        result += '=';
    }
    return result;
}

// ============================================================
// 调用自建跌倒检测服务（使用 HTTPClient，正确处理 HTTP 响应）
// ============================================================
bool callFallDetectServer(const String& base64Img,
                          float* outConf, String* outDetail,
                          String* outImageUrl, String* outImageFile) {

    WiFiClient client;
    HTTPClient http;
    http.begin(client, AI_SERVER_HOST, AI_SERVER_PORT, AI_SERVER_PATH);
    http.addHeader("Content-Type", "application/json");
    http.setTimeout(10000);

    String payload = String("{\"image\":\"") + base64Img + "\"}";
    int httpCode = http.POST(payload);

    if (httpCode != 200) {
        Serial.printf("[AI] HTTP error: %d\n", httpCode);
        http.end();
        *outDetail = "Server HTTP error";
        return false;
    }

    String body = http.getString();
    http.end();

    Serial.printf("[AI] Response %d bytes\n", body.length());

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, body);
    if (err) {
        *outDetail = "JSON parse error";
        Serial.printf("[AI] JSON err: %s\n", err.c_str());
        Serial.printf("[AI] body: %s\n", body.substring(0, 200).c_str());
        return false;
    }

    *outConf      = doc["confidence"] | 0.0f;
    *outDetail    = String(doc["detail"] | "");
    *outImageFile = String(doc["img_file"] | "");
    bool isFall   = doc["fall"] | false;

    // 自己拼 URL + 时间戳防缓存
    if (outImageFile->length() > 0) {
        *outImageUrl = String("http://") + AI_SERVER_HOST + ":5000/images/"
                       + *outImageFile + "?t=" + String(millis(), HEX);
    } else {
        *outImageUrl = String(doc["image_url"] | "");
    }

    Serial.printf("[AI] file=%s\n", outImageFile->c_str());
    Serial.printf("[AI] URL=%s\n", outImageUrl->c_str());
    return isFall;
}

// ============================================================
// 拍照 → AI 分析 → MQTT 上报
// ============================================================
bool captureAndReport() {
    // 1) 拍照
    camera_fb_t* fb = esp_camera_fb_get();
    if (!fb) {
        Serial.println("[CAM] Capture failed");
        return false;
    }
    Serial.printf("[CAM] %u bytes JPEG\n", fb->len);

    // 2) Base64 编码（然后立即释放 JPEG 缓冲区）
    String b64 = encodeBase64(fb->buf, fb->len);
    esp_camera_fb_return(fb);
    fb = NULL;
    Serial.printf("[Base64] %u chars, first10=%s\n", b64.length(), b64.substring(0, 10).c_str());

    // 3) 调用自建跌倒检测服务
    float   conf      = 0.0f;
    String  detail    = "";
    String  imageUrl  = "";
    String  imageFile = "";
    bool    isFall    = callFallDetectServer(b64, &conf, &detail, &imageUrl, &imageFile);
    Serial.printf("[AI] %s conf=%.2f | %s\n",
                  isFall ? "FALL" : "OK", conf, detail.c_str());

    // 4) 发布 MQTT 上报（图片 URL，不传 base64）
    JsonDocument doc;
    doc["device_id"]     = MQTT_CLIENT;
    doc["source_device"] = srcDeviceId;
    doc["source_mac"]    = srcMac;
    doc["event"]         = isFall ? "fall_verified" : "normal";
    doc["ai_verdict"]    = isFall;
    doc["confidence"]    = serialized(String(conf, 3));
    doc["analysis"]      = detail;
    doc["image_url"]     = imageUrl;
    doc["image_file"]    = imageFile;
    doc["timestamp"]     = (uint32_t)(millis() / 1000);

    char buf[1024];
    serializeJson(doc, buf, sizeof(buf));

    bool ok = mqttClient.publish(TOPIC_FALL_REPORT, buf);
    Serial.printf("[MQTT] %s → %s\n", TOPIC_FALL_REPORT, ok ? "OK" : "FAIL");
    return ok;
}

// ============================================================
// setup & loop
// ============================================================
void setup() {
    Serial.begin(115200);
    delay(500);
    Serial.println("=== ESP32-CAM BOOT ===");
    delay(100);

    // ---- 摄像头初始化 ----
    camera_config_t cfg;
    cfg.ledc_channel = LEDC_CHANNEL_0;
    cfg.ledc_timer   = LEDC_TIMER_0;
    cfg.pin_d0       = Y2_GPIO_NUM;
    cfg.pin_d1       = Y3_GPIO_NUM;
    cfg.pin_d2       = Y4_GPIO_NUM;
    cfg.pin_d3       = Y5_GPIO_NUM;
    cfg.pin_d4       = Y6_GPIO_NUM;
    cfg.pin_d5       = Y7_GPIO_NUM;
    cfg.pin_d6       = Y8_GPIO_NUM;
    cfg.pin_d7       = Y9_GPIO_NUM;
    cfg.pin_xclk     = XCLK_GPIO_NUM;
    cfg.pin_pclk     = PCLK_GPIO_NUM;
    cfg.pin_vsync    = VSYNC_GPIO_NUM;
    cfg.pin_href     = HREF_GPIO_NUM;
    cfg.pin_sccb_sda = SIOD_GPIO_NUM;
    cfg.pin_sccb_scl = SIOC_GPIO_NUM;
    cfg.pin_pwdn     = PWDN_GPIO_NUM;
    cfg.pin_reset    = RESET_GPIO_NUM;
    cfg.xclk_freq_hz = 20000000;
    cfg.pixel_format = PIXFORMAT_JPEG;
    cfg.frame_size   = FRAMESIZE_CIF;   // 400x296, ~25-30KB JPEG
    cfg.jpeg_quality = 15;
    cfg.fb_count     = 2;   // 双缓冲：应用处理 frame N 时 DMA 同时捕获 frame N+1
    cfg.grab_mode    = CAMERA_GRAB_LATEST;

    esp_err_t err = esp_camera_init(&cfg);
    if (err != ESP_OK) {
        Serial.printf("[CAM] Init failed: 0x%x\n", err);
        return;
    }
    Serial.println("[CAM] Init OK");

    sensor_t* sensor = esp_camera_sensor_get();
    ov5640.start(sensor);
    if (ov5640.focusInit() == 0)
        Serial.println("[CAM] OV5640 Focus Init OK");
    if (ov5640.autoFocusMode() == 0)
        Serial.println("[CAM] Auto Focus OK");

    // ---- 网络初始化 ----
    setupWiFi();
    if (!discoverServer()) {
        // UDP 失败（WiFi 路由器可能拦截广播），尝试兜底 IP
        strcpy(AI_SERVER_HOST, FALLBACK_IP);
        Serial.printf("[Discover] Using fallback: %s\n", AI_SERVER_HOST);
    }
    setupMQTT();
    reconnectMQTT();
}

void loop() {
    mqttClient.loop();

    if (fallPending) {
        fallPending = false;
        captureAndReport();
    }

    // 每 30 秒发一次心跳确认 MQTT 在线
    static unsigned long lastHeartbeat = 0;
    if (millis() - lastHeartbeat > 30000) {
        lastHeartbeat = millis();
        if (mqttClient.connected()) {
            mqttClient.publish("device/heartbeat", MQTT_CLIENT);
            Serial.println("[MQTT] Heartbeat sent");
        }
    }

    if (!mqttClient.connected()) {
        reconnectMQTT();
    }

    ov5640.getFWStatus();
    delay(10);
}
