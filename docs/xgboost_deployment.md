# XGBoost 端侧 AI 模型部署详解

## 一、部署架构

```
Python 训练                 模型转换                    嵌入式部署
┌──────────┐    ONNX    ┌──────────────┐    C Array    ┌──────────────┐
│ XGBoost  │ ────────→  │ onnx_tree_   │ ────────→     │ xgb_model.c  │
│ 训练脚本 │  导出ONNX  │ to_c.py      │  生成C代码    │ (WS63 推理)  │
└──────────┘            └──────────────┘               └──────────────┘
     ↑                        ↑                              ↑
  训练数据              ONNX格式中间件               RISC-V 240MHz
  (传感器采集)          (TreeEnsembleClassifier)     (实时推理)
```

## 二、模型参数

| 参数 | 值 | 说明 |
|------|-----|------|
| 模型类型 | XGBoost Binary Classifier | 二分类（摔倒/正常） |
| 决策树数量 | 200 棵 | `XGB_TREE_COUNT = 200` |
| 总节点数 | 10,442 个 | `XGB_NODE_COUNT = 10442` |
| 输入特征 | 36 维 | `XGB_FEATURE_COUNT = 36` |
| 后处理 | Sigmoid | 概率输出 0~1 |

## 三、特征工程

### 3.1 传感器数据采集

- **传感器**：MPU6050 六轴 IMU（加速度计 + 陀螺仪）
- **接口**：I2C，总线 ID=1，SCL=GPIO16，SDA=GPIO15
- **采样率**：1ms 间隔
- **滑动窗口**：6 个采样点

### 3.2 特征向量构建（36 维）

每个采样点提取 6 个特征，6 个采样点组成 36 维向量：

```
特征索引  |  传感器        |  说明
----------|---------------|------------------
 0 ~  5   |  第 1 个采样   | accel[0], accel[1], accel[2], gyro[0], gyro[1], gyro[2]
 6 ~ 11   |  第 2 个采样   | 同上
12 ~ 17   |  第 3 个采样   | 同上
18 ~ 23   |  第 4 个采样   | 同上
24 ~ 29   |  第 5 个采样   | 同上
30 ~ 35   |  第 6 个采样   | 同上
```

### 3.3 数据归一化

```c
// 加速度：除以 16G 量程灵敏度，归一化到 ±1g
feature[i*6+0] = (float)accel[0] / ACCEL_SENSITIVITY_16G;

// 陀螺仪：除以 250°/s 量程灵敏度，归一化到 ±1
feature[i*6+3] = (float)gyro[0] / GYRO_SENSITIVITY_250DPS;
```

## 四、模型推理流程

### 4.1 推理函数调用链

```
xgb_fill_sensor_features()     ← 采集 6 个样本，构建 36 维特征
        ↓
xgb_predict_proba(features)    ← 模型推理，输出概率
        ↓
xgb_predict_score(features)    ← 遍历 200 棵决策树，累加分数
        ↓
xgb_sigmoid(score)             ← 转换为概率 p1
        ↓
后处理判断                       ← 物理阈值 + EMA + 投票
```

### 4.2 决策树遍历算法

```c
float xgb_predict_score(const float *features) {
    float score = -0.2222f;  // base_score（模型偏置）

    // 遍历 200 棵树
    for (int t = 0; t < 200; ++t) {
        int idx = XGB_TREE_START[t];  // 该树的起始节点索引

        // 沿分支走到叶节点
        while (1) {
            if (XGB_NODE_MODE[idx] == NODE_MODE_LEAF) {
                score += XGB_LEAF_SCORE[idx];  // 累加叶节点分数
                break;
            }
            // 内部节点：按特征值分裂
            int fid = XGB_NODE_FEATURE[idx];      // 特征索引
            float v = features[fid];               // 特征值
            int take_true = (v < XGB_NODE_VALUE[idx]) ? 1 : 0;  // 阈值比较
            int next_id = take_true ? XGB_NODE_TRUE[idx] : XGB_NODE_FALSE[idx];
            idx = XGB_TREE_START[t] + next_id;    // 跳转到子节点
        }
    }
    return score;
}
```

### 4.3 概率转换

```c
// Sigmoid 函数：score → [0, 1] 概率
float xgb_sigmoid(float x) {
    if (x >= 0.0f) {
        float z = expf(-x);
        return 1.0f / (1.0f + z);
    }
    float z = expf(x);
    return z / (1.0f + z);
}

// p1 = sigmoid(score)，p1 越大越可能是摔倒
```

## 五、模型转换流程

### 5.1 Python 训练 → ONNX

```python
import xgboost as xgb
import onnx
from onnxmltools import convert_xgboost

# 1. 训练 XGBoost 模型
model = xgb.XGBClassifier(
    n_estimators=200,
    max_depth=6,
    learning_rate=0.1,
    objective='binary:logistic'
)
model.fit(X_train, y_train)

# 2. 导出为 ONNX 格式
onnx_model = convert_xgboost(model, initial_types=[('features', FloatTensorType([1, 36]))])
onnx.save(onnx_model, "fall_detection.onnx")
```

### 5.2 ONNX → C 代码

```bash
python onnx_tree_to_c.py \
    --model fall_detection.onnx \
    --out-c xgb_model.c \
    --out-h xgb_model.h
```

**转换脚本** (`onnx_tree_to_c.py`) 生成：

| C 数组 | 大小 | 说明 |
|--------|------|------|
| `XGB_TREE_START[200]` | 200 × 4B = 800B | 每棵树的起始节点索引 |
| `XGB_NODE_MODE[10442]` | 10KB | 节点类型（叶/分支） |
| `XGB_NODE_FEATURE[10442]` | 40KB | 每个节点检查的特征索引 |
| `XGB_NODE_VALUE[10442]` | 40KB | 每个节点的分裂阈值 |
| `XGB_NODE_TRUE[10442]` | 40KB | 左子节点索引 |
| `XGB_NODE_FALSE[10442]` | 40KB | 右子节点索引 |
| `XGB_NODE_MISSING_TRUE[10442]` | 10KB | 缺失值处理 |
| `XGB_LEAF_SCORE[10442]` | 40KB | 叶节点输出分数 |

**模型总大小**：约 **220KB**（全部为 const 数组，存放在 Flash 中）

## 六、后处理逻辑

模型输出概率后，经过多层后处理确认摔倒：

```
模型输出 p1 (概率)
    ↓
┌─ 物理阈值检查 ─────────────────────────────┐
│  加速度 ≥ 1.3g  或  角速度 ≥ 80dps          │
│  极端运动：加速度 ≥ 2.9g 或 角速度 ≥ 250dps │
└────────────────────────────────────────────┘
    ↓
┌─ EMA 平滑 ────────────────────────────────┐
│  prob1_ema = 0.52 × p1 + 0.48 × 上次_ema  │
│  防止单次噪声触发误报                       │
└────────────────────────────────────────────┘
    ↓
┌─ 投票确认 ────────────────────────────────┐
│  连续 1 次确认即触发（FALL_CONSEC_REQUIRED）│
│  防止瞬时干扰                               │
└────────────────────────────────────────────┘
    ↓
┌─ 冷却期 ──────────────────────────────────┐
│  确认后 900ms 内不重复报警                  │
│  防止同一次摔倒多次上报                     │
└────────────────────────────────────────────┘
    ↓
最终判断：Fall = true / false
```

## 七、部署到 WS63

### 7.1 文件清单

| 文件 | 说明 |
|------|------|
| `xgb_model.h` | 模型接口声明（3 个函数） |
| `xgb_model.c` | 模型数据 + 推理代码（~220KB） |
| `sle_fall_detector.c` | 传感器采集 + 后处理 + SLE 通信 |
| `5050driver.c/h` | MPU6050 I2C 驱动 |

### 7.2 内存占用

| 区域 | 占用 | 说明 |
|------|------|------|
| Flash（模型数据） | ~220KB | const 数组，不占 RAM |
| RAM（运行时） | ~10KB | 特征缓冲区 + 树遍历栈 |
| 总 RAM | ~93KB | 含系统 + SLE + WiFi |

### 7.3 推理性能

| 指标 | 值 |
|------|-----|
| 单次推理耗时 | ~140ms |
| 传感器采集耗时 | 6ms（6 × 1ms） |
| 单次检测周期 | ~150ms |
| 检测频率 | ~6.7 次/秒 |

## 八、模型更新流程

```
1. 采集新的传感器数据（正常 + 摔倒）
2. Python 重新训练 XGBoost 模型
3. 导出 ONNX → 运行 onnx_tree_to_c.py → 生成新的 xgb_model.c
4. 替换固件中的 xgb_model.c
5. 重新编译烧录
```
