#ifndef SLE_FALL_COLLECTOR_H
#define SLE_FALL_COLLECTOR_H

#include "errcode.h"

/* SLE 指令定义 */
#define SLE_CMD_STOP_DETECT     0x00
#define SLE_CMD_START_DETECT    0x01

/* SLE 结果定义 */
#define SLE_RESULT_NO_FALL      0x00
#define SLE_RESULT_FALL         0x10

/* 最大连接检测板数量 */
#define MAX_DETECTORS  8

/* UUID（与检测板一致） */
#define SLE_UUID_SERVER_SERVICE  0xABCD
#define SLE_UUID_SERVER_PROPERTY 0x3344

/* 收集板入口 */
void sle_collector_entry(void);

#endif
