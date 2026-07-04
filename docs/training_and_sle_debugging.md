# XGBoost 模型训练与星闪通信调试记录

## 第一部分：XGBoost 模型训练

### 1.1 训练流程

```
数据采集 → 数据预处理 → 特征工程 → 模型训练 → 模型评估 → ONNX 导出 → C 代码转换 → 嵌入式部署
```

#### 数据采集
- **传感器**：MPU6050 六轴 IMU（加速度计 + 陀螺仪）
- **采集方式**：通过 WS63 I2C 读取传感器原始数据
- **数据标注**：正常活动（走路、站立、坐下）标记为 0，摔倒动作标记为 1
- **采样率**：1ms 间隔，6 个采样点组成一个滑动窗口

#### 特征工程
每个样本提取 36 维特征：
- 6 个时间窗口 × 6 个传感器轴（ax, ay, az, gx, gy, gz）
- 数据归一化：
  - 加速度：`accel / ACCEL_SENSITIVITY_16G`（归一化到 ±1g）
  - 陀螺仪：`gyro / GYRO_SENSITIVITY_250DPS`（归一化到 ±1）

#### 模型训练（Python）
```python
import xgboost as xgb
from onnxmltools import convert_xgboost
from onnxconverter_common import FloatTensorType

# 1. 加载训练数据
# X_train: (N, 36) 特征矩阵
# y_train: (N,) 标签（0=正常, 1=摔倒）

# 2. 训练 XGBoost 二分类模型
model = xgb.XGBClassifier(
    n_estimators=200,       # 200 棵决策树
    max_depth=6,            # 最大深度
    learning_rate=0.1,      # 学习率
    objective='binary:logistic',
    eval_metric='logloss'
)
model.fit(X_train, y_train)

# 3. 评估模型
y_pred = model.predict(X_test)
accuracy = accuracy_score(y_test, y_pred)
print(f"Accuracy: {accuracy:.4f}")

# 4. 导出为 ONNX 格式
initial_types = [('features', FloatTensorType([1, 36]))]
onnx_model = convert_xgboost(model, initial_types=initial_types)
onnx.save(onnx_model, 'model.onnx')
```

#### ONNX → C 转换
使用 `onnx_tree_to_c.py` 脚本将 ONNX 模型转换为 C 数组：
```bash
python onnx_tree_to_c.py \
    --model model.onnx \
    --out-c xgb_model.c \
    --out-h xgb_model.h
```

生成的 C 代码包含：
- `XGB_TREE_START[200]` — 每棵树的起始节点索引
- `XGB_NODE_MODE[10442]` — 节点类型（叶/分支）
- `XGB_NODE_FEATURE[10442]` — 特征索引
- `XGB_NODE_VALUE[10442]` — 分裂阈值
- `XGB_NODE_TRUE/FALSE[10442]` — 左右子节点
- `XGB_LEAF_SCORE[10442]` — 叶节点分数

### 1.2 模型规模

| 指标 | 值 |
|------|-----|
| 决策树数量 | 200 棵 |
| 总节点数 | 10,442 个 |
| 输入特征 | 36 维 |
| 模型大小 | ~220KB（const 数组） |
| 单次推理耗时 | ~140ms |

### 1.3 后处理逻辑

模型输出概率后，经过多层后处理：
1. **物理阈值**：加速度 ≥ 1.5g 或角速度 ≥ 90dps
2. **EMA 平滑**：概率指数移动平均，防止单次噪声
3. **投票确认**：连续 1 次确认即触发
4. **冷却期**：确认后 2 秒内不重复报警

---

## 第二部分：星闪（SLE）一对多通信调试

### 2.1 架构概述

```
多个检测板 (SLE Server)  ──SLE 无线──→  收集板 (SLE Client)  ──WiFi/MQTT──→  云平台
```

- **协议**：SLE SSAP（类 BLE GATT）
- **角色**：Server = 检测板（广播），Client = 收集板（扫描连接）
- **连接数**：最多 8 个检测板同时连接

### 2.2 踩坑记录

#### 问题 1：广播扫不到设备

**现象**：收集板扫描不到检测板的广播。

**原因**：直接调用 `sle_start_announce()` 而不初始化广播参数。广播的地址、名称、功率、数据全为空。

**修复**：
```c
// 必须按顺序调用：
sle_announce_register_cbks();    // 注册回调
sle_set_announce_param();        // 设置广播参数
sle_set_announce_data();         // 设置广播数据
sle_set_local_addr();            // 设置本地地址
sle_set_local_name();            // 设置设备名称
sle_start_announce();            // 启动广播
```

#### 问题 2：MTU 交换失败 err_code:2

**现象**：连接后立即断开，`ssapc_exchange_info_req` 返回 err_code:2。

**原因**：MTU 值不匹配。demo 用 520，我们用 300。

**修复**：`SLE_MTU_SIZE_DEFAULT = 520`（与 demo 一致）。

#### 问题 3：Server 主动断连 disc:0x10

**现象**：Server 在收到 Client 的 MTU 交换请求后主动断开。

**原因**：Server 的 `pair_complete_cbk` 中调用 `ssaps_set_info()` 与 Client 的 `ssapc_exchange_info_req` 冲突。

**修复**：在 `connect_state_cbk` 中立即调用 `ssaps_set_info()`，确保 MTU 协商在连接建立时就完成：
```c
if (conn_state == SLE_ACB_STATE_CONNECTED) {
    g_conn_id = conn_id;
    g_connected = 1;
    // 立即设置 SSAP info，确保 MTU 协商
    ssap_exchange_info_t info = {0};
    info.mtu_size = SLE_MTU_SIZE_DEFAULT;
    info.version = 1;
    ssaps_set_info(g_server_id, &info);
}
```

#### 问题 4：扫描不到设备（被动扫描）

**现象**：收集板扫描不到检测板，`seek_result_cbk` 不触发。

**原因**：使用被动扫描 `seek_type[0] = 0`，SDK 需要主动扫描。

**修复**：`param.seek_type[0] = 1`（Active Scan）。

#### 问题 5：初始化顺序错误

**现象**：连接不稳定，err_code:2 反复出现。

**原因**：初始化流程与 demo 不一致。demo 使用 re-entrant 模式。

**正确流程**：
1. Task 函数 → `init()` → 延时 → 注册回调 → `enable_sle()`
2. `enable_cbk` → 再次 `init()` → 再次注册 + `enable_sle()` → 启动扫描

#### 问题 6：扫描结果刷屏

**现象**：连接后 `seek_result_cbk` 反复触发，刷屏。

**原因**：`sle_start_seek()` 在 `connect_state_cbk` 末尾无条件调用，导致扫描不停止。每次扫描到同一设备都触发回调。

**修复**：
- `g_connecting` 在连接成功后不重置为 0
- `seek_result_cbk` 检查 `g_connecting` 跳过重复设备

#### 问题 7：SSAP client_id 不匹配

**现象**：`ssapc_exchange_info_req` 失败。

**原因**：`client_id` 值与 demo 不一致。demo 在 `connect_state_cbk` 中用 `client_id=1`，在 `pair_complete_cbk` 中用 `client_id=0`。

**修复**：
```c
// connect_state_cbk:
ssapc_exchange_info_req(1, conn_id, &info);  // client_id=1

// pair_complete_cbk:
ssapc_exchange_info_req(0, conn_id, &info);  // client_id=0
```

#### 问题 8：上电顺序敏感

**现象**：先给 Client 通电能连接，先给 Server 通电就不断断连。

**原因**：Server 先启动时，SSAP 层可能还未完全就绪就收到 Client 的连接请求。

**修复**：在 `connect_state_cbk` 中立即调用 `ssaps_set_info()`，不依赖 `pair_complete_cbk`。

#### 问题 9：30 秒空闲断连

**现象**：连接约 30 秒后自动断开，`disc:0x11`（本端断链）。

**原因**：SLE 协议栈内部有隐藏的空闲超时（约 30 秒），SDK 未暴露配置接口。

**解决方案**：心跳保活 + 自动重连。检测板每 ~4 秒发送一次心跳数据，断连后自动重新扫描连接。

### 2.3 关键经验总结

| 经验 | 说明 |
|------|------|
| **严格复制 demo** | SDK 行为可能和直觉不同，不要自创流程 |
| **MTU 必须一致** | 客户端和服务端的 MTU 值必须匹配 |
| **初始化顺序关键** | re-entrant 模式：enable_cbk 中再次 init + enable_sle |
| **client_id 要对齐** | 不同 API 调用的 client_id 值必须与 demo 一致 |
| **广播完整初始化** | 不能跳过任何初始化步骤 |
| **心跳保活** | SLE 有隐藏超时，必须定期发送数据 |
| **自动重连** | 断连后等 3 秒再重连，避免循环断连 |
| **先跑通 demo** | 在 demo 基础上改，不要一步到位改架构 |

### 2.4 广播参数对照表

| 参数 | Demo 值 | 说明 |
|------|---------|------|
| `announce_tx_power` | 20 dBm | 广播功率 |
| `conn_interval` | 0x64 (12.5ms) | 连接间隔 |
| `conn_max_latency` | 0x1F3 (499) | 最大延迟 |
| `supervision_timeout` | 0x1F4 (5s) | 监督超时 |
| `SLE_MTU_SIZE_DEFAULT` | 520 | 最大传输单元 |
| `seek_type[0]` | 1 (Active) | 扫描模式 |
