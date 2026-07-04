#ifndef SLE_FALL_MQTT_H
#define SLE_FALL_MQTT_H

#include "errcode.h"

/* MQTT 任务参数 */
#define MQTT_TASK_STACK_SIZE  0x2000
#define MQTT_TASK_PRIO        (osPriority_t)(17)

/* 初始化 WiFi + MQTT 连接（阻塞，运行在独立任务中） */
void mqtt_init_task(const char *argument);

/* 发送摔倒事件到 MQTT（线程安全，从 SLE 回调中调用）
 * mac: 检测板 MAC 地址（6字节），可为 NULL */
int mqtt_publish_fall(uint8_t fall_flag, uint8_t prob_pct, uint8_t consec, const uint8_t *mac);

#endif
