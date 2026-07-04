# ESP32-CAM 与 WS63 MQTT 通信协议 v1.0

## 一、MQTT 连接信息

| 项目 | 值 |
|------|-----|
| Broker 地址 | `h13f6185.ala.cn-hangzhou.emqxsl.cn` |
| 端口 | `8883`（MQTT over TLS） |
| 用户名 | `YOUR_MQTT_USERNAME` |
| 密码 | `YOUR_MQTT_PASSWORD` |
| Client ID | `ws63_xxx`（自行命名，不可与 ESP32 的 `esp32cam_fall_001` 重复） |

## 二、通信流程

```
WS63 检测到摔倒
      │
      │  publish → fall/alert
      ▼
ESP32-CAM 收到消息
      │
      │  拍照 → 调用 AI 服务二次验证
      │
      │  publish → fall/report
      ▼
上层平台 / App 订阅 fall/report 获取结果
```

## 三、Topic 定义

### WS63 发布：`fall/alert`

WS63 检测到疑似摔倒时发布此消息，ESP32-CAM 订阅此 topic。

### ESP32-CAM 发布：`fall/report`

ESP32-CAM 完成拍照和 AI 二次判断后发布结果，上层平台订阅此 topic。

## 四、消息格式（JSON）

### fall/alert（WS63 → ESP32-CAM）

```json
{
  "event": "fall",
  "device_id": "ws63_001",
  "mac": "AA:BB:CC:DD:EE:FF",
  "timestamp": 1720000000
}
```

| 字段 | 类型 | 必填 | 说明 |
|------|------|:---:|------|
| event | string | 是 | 固定值 `"fall"`，ESP32-CAM 只响应此值 |
| device_id | string | 是 | WS63 设备标识，用于上报来源 |
| mac | string | 是 | 摔倒检测板的 MAC 地址，用于精确定位设备 |
| timestamp | int | 是 | Unix 时间戳（秒） |

### fall/report（ESP32-CAM → 平台）

```json
{
  "device_id": "esp32cam_fall_001",
  "source_device": "ws63_001",
  "source_mac": "AA:BB:CC:DD:EE:FF",
  "event": "fall_verified",
  "ai_verdict": true,
  "confidence": 0.85,
  "analysis": "angle=72 ratio=1.35",
  "timestamp": 1720000001
}
```

| 字段 | 类型 | 说明 |
|------|------|------|
| device_id | string | ESP32-CAM 设备标识 |
| source_device | string | 触发来源（WS63 的 device_id） |
| source_mac | string | 摔倒检测板 MAC 地址（透传自 fall/alert） |
| event | string | `"fall_verified"` 确认摔倒 / `"normal"` 未确认 |
| ai_verdict | bool | AI 判断结果：true=摔倒，false=正常 |
| confidence | float | 置信度 0~1 |
| analysis | string | 分析详情（姿态角度等） |
| timestamp | int | Unix 时间戳（秒） |

## 五、注意事项

1. **QoS**：建议使用 QoS 1，确保消息不丢失
2. **TLS**：连接端口为 8883，需支持 TLS（跳过证书验证即可）
3. **Client ID 唯一**：不可与其他设备重复，否则会互相踢线
4. **掉线重连**：ESP32-CAM 已实现自动重连，WS63 端也需实现
5. **测试方法**：可用 [MQTTX](https://mqttx.app/) 客户端模拟任一角色测试
