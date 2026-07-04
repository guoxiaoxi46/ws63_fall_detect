# SLE 摔倒检测系统 — MQTT 对接文档

## 系统架构

```
多个检测板 (SLE Server)  ──SLE 无线──→  收集板 (SLE Client)  ──WiFi/MQTT──→  云平台/网站
      ↑ 每个板独立检测摔倒                      ↑ 汇总所有板的结果
```

## MQTT 连接信息

| 项目 | 值 |
|---|---|
| Broker 地址 | `h13f6185.ala.cn-hangzhou.emqxsl.cn` |
| 端口 | `8883`（MQTTS / SSL） |
| 协议 | `ssl://`（TLS 加密） |
| Client ID | `sle_fall_collector` |
| 用户名 | `YOUR_MQTT_USERNAME` |
| 密码 | `YOUR_MQTT_PASSWORD` |
| QoS | `1`（至少一次） |
| Keep Alive | `60` 秒 |

## Topic 定义

### 上报（设备 → 平台）

| Topic | 说明 |
|---|---|
| `v1/devices/me/telemetry` | 摔倒检测结果上报 |

### 下发（平台 → 设备）

| Topic | 说明 |
|---|---|
| `v1/devices/me/rpc/request/+` | 接收平台命令（`+` 为命令 ID） |
| `v1/devices/me/rpc/response/{id}` | 响应平台命令 |

## 上报数据格式

### 摔倒事件

```json
{
  "device_id": "04:01:06:08:06:03",
  "Fall": true,
  "Prob": 72,
  "Vote": 2
}
```

### 心跳数据（无摔倒）

```json
{
  "device_id": "04:01:06:08:06:03",
  "Fall": false,
  "Prob": 35,
  "Vote": 0
}
```

### 字段说明

| 字段 | 类型 | 范围 | 说明 |
|---|---|---|---|
| `device_id` | string | MAC 地址 | 检测板唯一标识（如 `04:01:06:08:06:03`），用于区分哪个板子 |
| `Fall` | boolean | `true` / `false` | 是否确认摔倒 |
| `Prob` | integer | 0 ~ 100 | XGBoost 模型判断摔倒的概率百分比 |
| `Vote` | integer | 0 ~ 2 | 连续确认摔倒的次数（投票机制，≥2 才确认摔倒） |

### 确认摔倒条件

同时满足以下条件时 `Fall` 为 `true`：
1. XGBoost 模型预测 `label=1`（摔倒）
2. 概率 `Prob ≥ 72%` 或极端运动时 `≥ 68%`
3. EMA 平滑概率 `≥ 0.56`
4. 连续确认次数 `Vote ≥ 2`
5. 不在冷却期（摔倒确认后 900ms 内不重复报警）

## 硬件标识

每个检测板有唯一 MAC 地址，已包含在 MQTT 上报的 `device_id` 字段中。

| 板子 | MAC 地址 | 物理位置（需填写） |
|---|---|---|
| 检测板 A | `04:01:06:08:06:03` | |
| 检测板 B | （新增板子时分配） | |
| 检测板 C | （新增板子时分配） | |

> 前端可通过 `device_id` 字段区分不同检测板，建议建立 MAC → 位置的映射表。

## 通信流程

```
1. 收集板开机 → 连接 WiFi → 连接 MQTT Broker
2. 收集板扫描 → 发现检测板 → SLE 连接
3. 检测板持续检测，每 ~4 秒发送心跳（Fall=false）
4. 检测板检测到摔倒 → 立即发送（Fall=true）
5. 收集板收到 SLE 数据 → 通过 MQTT 上报到平台
6. 平台网站接收 MQTT 消息 → 更新界面显示
```

## 注意事项

1. **SSL 连接**：使用 8883 端口 + `ssl://` 前缀，TLS 加密传输
2. **心跳频率**：检测板每 ~4 秒发送一次心跳（Fall=false），用于保活
3. **SLE 断连重连**：SLE 连接约 30 秒会自动断连重连，MQTT 连接不受影响
4. **QoS=1**：消息至少送达一次，平台端需做去重处理
5. **上电顺序**：建议先给收集板通电，再给检测板通电
