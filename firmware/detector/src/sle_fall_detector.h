#ifndef SLE_FALL_DETECTOR_H
#define SLE_FALL_DETECTOR_H

#include "errcode.h"

/* SLE 指令定义 */
#define SLE_CMD_STOP_DETECT     0x00
#define SLE_CMD_START_DETECT    0x01

/* SLE 结果定义 */
#define SLE_RESULT_NO_FALL      0x00
#define SLE_RESULT_FALL         0x10

/* UUID */
#define SLE_UUID_SERVER_SERVICE  0xABCD
#define SLE_UUID_SERVER_PROPERTY 0x3344

/* 检测板入口 */
void sle_fall_detector_entry(void);

#endif
