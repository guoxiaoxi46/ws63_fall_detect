# WS63 智能摔倒检测系统

基于星闪（SLE）一对多通信和 XGBoost 端侧 AI 的智能摔倒检测系统。

## 系统架构

```
多个 WS63 检测板 (SLE Server)  ──SLE 无线──→  WS63 网关 (SLE Client)  ──WiFi/MQTT──→  云平台
        ↑ MPU6050 + XGBoost AI                      ↑ 汇总 + MQTT 上报
        │                                            │
        └──────── 每个板独立检测摔倒 ─────────────────┘
```

## 功能特性

- **端侧 AI**：XGBoost 200 棵决策树模型，140ms 推理，6.7Hz 检测频率
- **星闪一对多**：一个网关同时管理多个检测板，低功耗低时延
- **MQTT 上报**：TLS 加密上报到 EMQX 云平台
- **ESP32-CAM**：拍照验证 + 云端 AI 二次确认

## 项目结构

```
├── firmware/
│   ├── detector/          # 检测板固件（SLE Server + XGBoost）
│   │   └── src/
│   │       ├── sle_fall_detector.c  # 核心：检测 + SLE 通信
│   │       ├── xgb_model.c          # XGBoost 模型（200 棵树）
│   │       ├── sle_fall_server_adv.c # 广播模块
│   │       └── 5050driver.c         # MPU6050 驱动
│   ├── collector/         # 收集板固件（SLE Client + MQTT）
│   │   └── src/
│   │       ├── sle_fall_collector.c # 多连接管理
│   │       ├── sle_fall_mqtt.c      # MQTT 上报
│   │       └── wifi/                # WiFi 连接
│   └── esp32_cam/         # ESP32-CAM 固件
│       └── main.cpp
├── server/                # Python 服务端
│   └── app.py
├── scripts/               # 工具脚本
│   └── onnx_tree_to_c.py  # ONNX → C 模型转换
└── docs/                  # 文档
    ├── project_intro.md   # 项目介绍
    ├── mqtt_integration.md # MQTT 对接文档
    ├── mqtt_protocol.md   # ESP32-CAM 通信协议
    ├── xgboost_deployment.md # 模型部署详解
    └── training_and_sle_debugging.md # 训练与调试记录
```

## 快速开始

### 编译固件

```bash
# 检测板
cd firmware/detector
export SDK_PATH=/path/to/ws63_sdk
export ADAPTOR_PATH=/path/to/adaptor
bash build.sh

# 收集板
cd firmware/collector
export SDK_PATH=/path/to/ws63_sdk
export ADAPTOR_PATH=/path/to/adaptor
bash build.sh
```

### 烧录

1. 先给收集板通电烧录
2. 再给检测板通电烧录

### 启动

1. 收集板开机 → 连接 WiFi → 连接 MQTT
2. 检测板开机 → 广播 → 被收集板发现连接
3. 检测板实时检测摔倒 → 通过 SLE 上报 → MQTT 推送云平台

## 技术栈

| 组件 | 技术 |
|------|------|
| 主控芯片 | WS63 (RISC-V 240MHz) |
| 传感器 | MPU6050 六轴 IMU |
| AI 模型 | XGBoost (200 棵树, 10442 节点) |
| 无线通信 | 星闪 SLE (一对多) |
| 云通信 | MQTT over TLS |
| 摄像头 | ESP32-CAM |
| 服务端 | Python Flask |

## 文档

- [项目介绍](docs/project_intro.md)
- [MQTT 对接文档](docs/mqtt_integration.md)
- [ESP32-CAM 通信协议](docs/mqtt_protocol.md)
- [XGBoost 模型部署详解](docs/xgboost_deployment.md)
- [训练与调试记录](docs/training_and_sle_debugging.md)

## License

MIT
