# 智能摔倒检测系统 — 项目概述

## 一、项目简介

基于 **WS63 星闪（SLE）** 无线通信和 **XGBoost 端侧 AI** 的智能摔倒检测系统。多个检测板通过星闪一对多架构实时监测摔倒事件，收集板汇总后通过 MQTT 上报云平台，ESP32-CAM 可接入进行二次 AI 验证。

```
┌─────────────┐     ┌─────────────┐     ┌─────────────┐     ┌──────────┐
│ 检测板 A    │     │ 检测板 B    │     │ 检测板 C    │     │ ESP32-CAM│
│ MPU6050     │     │ MPU6050     │     │ MPU6050     │     │ 拍照验证  │
│ XGBoost AI  │     │ XGBoost AI  │     │ XGBoost AI  │     │          │
│ SLE Server  │     │ SLE Server  │     │ SLE Server  │     │          │
└──────┬──────┘     └──────┬──────┘     └──────┬──────┘     └────┬─────┘
       │ SLE 无线           │                    │                 │
       └───────────────┬────┴────────────────────┘                 │
                       ▼                                           │
              ┌────────────────┐                                   │
              │   收集板       │       MQTT / TLS                  │
              │   SLE Client   │ ────────────────────────→  ┌──────┴──────┐
              │   WiFi + MQTT  │                             │  云平台/App  │
              └────────────────┘                             └─────────────┘
```

## 二、核心技术

### 2.1 端侧 AI：XGBoost 跌倒检测

- **模型**：200 棵决策树的 XGBoost 集成模型
- **特征**：36 维（6 个滑动窗口 × 6 轴传感器：加速度计 + 陀螺仪）
- **推理速度**：约 140ms/次（WS63 240MHz RISC-V）
- **传感器**：MPU6050 六轴 IMU，I2C 通信，采样间隔 1ms
- **检测逻辑**：多层判断机制
  - 模型预测概率 + 物理阈值（加速度、角速度）
  - EMA 概率平滑
  - 连续投票确认
  - 冷却期防重复报警

**AI 部署流程**：
```
训练数据采集 → Python 训练 XGBoost → 导出模型参数 → 移植到 WS63（C 实现推理）
```

### 2.2 星闪（SLE）一对多通信

- **协议**：SLE SSAP（类 BLE GATT 的服务属性协议）
- **架构**：多个 Server（检测板）+ 1 个 Client（收集板）
- **连接数**：最多同时连接 8 个检测板
- **广播名称**：`SLE_FALL_SERVE`（检测板广播）
- **扫描模式**：Active Scan（主动扫描）
- **通信方式**：Server 通过 `ssaps_notify_indicate` 发送摔倒结果给 Client

**星闪一对多关键流程**：

```
检测板 (Server)                    收集板 (Client)
    │                                  │
    │  ←── 广播 ──                     │  扫描中...
    │                                  │
    │  ── 被发现 ──→                   │  found device
    │                                  │
    │  ←── 连接 ──                     │  sle_connect_remote_device
    │                                  │
    │  ── 配对完成 ──→                 │  pair_complete_cbk
    │                                  │
    │  ←── MTU 协商 ──                 │  ssapc_exchange_info_req(1, ...)
    │                                  │
    │  ── SSAP 服务发现 ──→            │  find service → find property
    │                                  │
    │  ══ 心跳/摔倒数据 ══             │  notification_cbk
    │  (ssaps_notify_indicate)         │
    │                                  │
    │  ... 30 秒后断连自动重连 ...      │
```

**星闪踩坑记录**：

| 问题 | 原因 | 解决方案 |
|------|------|----------|
| 广播扫不到 | 未调用 `adv_init` 设置参数 | 必须完整初始化广播参数+地址+名称+功率 |
| MTU 交换失败 err_code:2 | MTU 值不匹配 | `SLE_MTU_SIZE_DEFAULT = 520`（与 demo 一致） |
| 连接后断开 | `pair_complete_cbk` 缺少 `ssaps_set_info` | 在 `connect_state_cbk` 和 `pair_complete_cbk` 都调用 |
| 上电顺序敏感 | Server 先上电时 SSAP 未就绪 | 连接回调中立即调用 `ssaps_set_info` |
| 被动扫描无结果 | SDK 要求主动扫描 | `seek_type[0] = 1`（Active Scan） |
| 30 秒断连 | SLE 协议栈硬编码限制 | 心跳保活 + 自动重连 |

### 2.3 MQTT 云平台对接

- **Broker**：EMQX（TLS 8883 端口）
- **协议**：MQTTS（SSL 加密）
- **上报 Topic**：`fall/alert`
- **数据格式**：JSON（device_id、mac、timestamp）
- **ESP32-CAM**：订阅 `fall/alert`，拍照验证后发布 `fall/report`

## 三、项目结构

```
hispark_ai/src/samples/oh/
├── xgboost/                    # 原始 XGBoost 示例（单机）
├── xgboost_sle_server/         # 检测板固件（Server 角色）
│   └── src/
│       ├── ai_main.c           # 入口
│       ├── sle_fall_detector.c # XGBoost 检测 + SLE Server
│       ├── sle_fall_server_adv.c # 广播模块
│       ├── xgb_model.c/h       # XGBoost 推理
│       └── 5050driver.c/h      # MPU6050 驱动
├── xgboost_sle_client/         # 收集板固件（Client 角色）
│   └── src/
│       ├── ai_main.c           # 入口
│       ├── sle_fall_collector.c # 多连接管理 + 数据接收
│       ├── sle_fall_mqtt.c/h   # MQTT 连接 + 上报
│       ├── wifi/wifi_connect.c # WiFi 连接
│       └── bsp/bsp.c           # GPIO
└── docs/
    ├── mqtt_integration.md     # MQTT 对接文档
    └── mqtt_protocol.md        # ESP32-CAM 通信协议
```

## 四、硬件配置

| 模块 | 型号 | 接口 | 说明 |
|------|------|------|------|
| 主控 | WS63 (Hi3861) | - | 星闪 + WiFi + RISC-V 240MHz |
| 传感器 | MPU6050 | I2C (SCL=GPIO16, SDA=GPIO15) | 六轴加速度计+陀螺仪 |
| WiFi | 内置 | - | 连接 MQTT Broker |
| 星闪 | 内置 | - | SLE 一对多通信 |

## 五、构建与烧录

### 检测板（Server）
```bash
cd hispark_ai/src/samples/oh/xgboost_sle_server
export SDK_PATH=/root/fbb_ws63/src
export ADAPTOR_PATH=/root/hisparkAI/hispark_ai/src/adaptor
bash build.sh
# 输出：output/ws63-ai-liteos-sample.fwpkg
```

### 收集板（Client）
```bash
cd hispark_ai/src/samples/oh/xgboost_sle_client
export SDK_PATH=/root/fbb_ws63/src
export ADAPTOR_PATH=/root/hisparkAI/hispark_ai/src/adaptor
bash build.sh
# 输出：output/ws63-ai-liteos-sample.fwpkg
```

**注意**：编译顺序影响 `config.py`，建议按 Server → Client 顺序编译。

## 六、上电顺序

1. **先给收集板通电**（Client 先启动扫描）
2. **再给检测板通电**（Server 启动后立即被发现连接）

反序上电也可工作，但连接速度稍慢。

## 七、关键参数

### 摔倒检测阈值

| 参数 | 值 | 说明 |
|------|-----|------|
| `FALL_PROB_TH` | 0.68 | 模型概率阈值 |
| `FALL_EMA_TH` | 0.52 | EMA 平滑概率阈值 |
| `FALL_CONSEC_REQUIRED` | 1 | 连续确认次数 |
| `FALL_G_TH_CENTI` | 130 (1.3g) | 加速度阈值 |
| `FALL_GYRO_TH_CENTI` | 8000 (80dps) | 角速度阈值 |
| `ALERT_COOLDOWN_MS` | 900 | 冷却期（防重复） |

### 星闪连接参数

| 参数 | 值 | 说明 |
|------|-----|------|
| `MTU_SIZE` | 520 | 最大传输单元 |
| `conn_interval` | 0x64 (12.5ms) | 连接间隔 |
| `conn_max_latency` | 0x1F3 (499) | 最大延迟 |
| `supervision_timeout` | 0x1F4 (5s) | 监督超时 |
| `announce_tx_power` | 20 dBm | 广播功率 |
