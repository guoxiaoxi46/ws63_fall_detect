/**
 * SLE Fall Detection Server - MQTT Module
 * WiFi 连接 → MQTT 连接 → 上报摔倒事件到 ThingsKit 云平台
 * 配置复用 ch4/mqtt/huawei_iot.c 的参数
 */

#include "soc_osal.h"
#include "app_init.h"
#include "cmsis_os2.h"
#include "debug_print.h"
#include "common_def.h"
#include <stdio.h>
#include <string.h>

#include "MQTTClientPersistence.h"
#include "MQTTClient.h"

extern int MQTTClient_init(void);

#include "wifi/wifi_connect.h"
#include "tcxo.h"
#include "sle_fall_mqtt.h"

/* MQTT 配置（与 mqtt_protocol.md 一致） */
#define SERVER_URI          "ssl://h13f6185.ala.cn-hangzhou.emqxsl.cn:8883"
#define CLIENT_ID           "ws63_fall_001"
#define USERNAME            "YOUR_MQTT_USERNAME"
#define PASSWORD            "YOUR_MQTT_PASSWORD"
#define TOPIC_FALL_ALERT    "fall/alert"
#define KEEP_ALIVE_INTERVAL 60
#define DELAY_TIME_MS       200

/* MQTT 全局状态 */
static MQTTClient g_mqtt_client = NULL;
static volatile uint8_t g_mqtt_connected = 0;
static char g_mqtt_send_buf[256] = {0};

/* 回调：连接丢失 */
static void mqtt_connlost(void *context, char *cause)
{
    unused(context);
    PRINT("[MQTT] Connection lost: %s\n", cause);
    g_mqtt_connected = 0;
}

/* 回调：消息到达（暂不处理下行命令） */
static int mqtt_message_arrived(void *context, char *topic_name, int topic_len, MQTTClient_message *message)
{
    unused(context);
    unused(topic_len);
    PRINT("[MQTT] recv topic: %s\n", topic_name);
    memset((char *)message->payload, 0, message->payloadlen);
    return 1;
}

/* 回调：发送确认 */
static void mqtt_delivered(void *context, MQTTClient_deliveryToken dt)
{
    unused(context);
    PRINT("[MQTT] delivery confirmed, token:%d\n", dt);
}

/* 发布消息 */
static int mqtt_publish(const char *topic, const char *msg)
{
    MQTTClient_message pubmsg = MQTTClient_message_initializer;
    MQTTClient_deliveryToken token;
    pubmsg.payload = (void *)msg;
    pubmsg.payloadlen = (int)strlen(msg);
    pubmsg.qos = 1;
    pubmsg.retained = 0;

    int ret = MQTTClient_publishMessage(g_mqtt_client, topic, &pubmsg, &token);
    if (ret != MQTTCLIENT_SUCCESS) {
        PRINT("[MQTT] publish fail ret:%d\n", ret);
        return ret;
    }
    PRINT("[MQTT] published [%s]: %s\n", topic, msg);
    return 0;
}

/* 发送摔倒事件（与 mqtt_protocol.md fall/alert 格式一致） */
int mqtt_publish_fall(uint8_t fall_flag, uint8_t prob_pct, uint8_t consec, const uint8_t *mac)
{
    unused(fall_flag);
    unused(prob_pct);
    unused(consec);

    if (!g_mqtt_connected || g_mqtt_client == NULL) {
        PRINT("[MQTT] not connected, skip publish\n");
        return -1;
    }

    char mac_str[18] = {0};
    if (mac != NULL) {
        snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        snprintf(mac_str, sizeof(mac_str), "unknown");
    }

    /* 时间戳：系统 tick 转秒（WS63 无 RTC，用开机时间） */
    uint32_t timestamp = (uint32_t)(uapi_tcxo_get_count() / 24000);

    memset(g_mqtt_send_buf, 0, sizeof(g_mqtt_send_buf));
    snprintf(g_mqtt_send_buf, sizeof(g_mqtt_send_buf),
             "{\"event\": \"fall\", \"device_id\": \"%s\", \"mac\": \"%s\", \"timestamp\": %u}",
             CLIENT_ID, mac_str, timestamp);

    return mqtt_publish(TOPIC_FALL_ALERT, g_mqtt_send_buf);
}

/* MQTT 主连接函数（参考 ch4/huawei_iot.c 的 mqtt_connect） */
static errcode_t mqtt_broker_connect(void)
{
    int ret;
    MQTTClient_connectOptions conn_opts = MQTTClient_connectOptions_initializer;

    MQTTClient_init();

    ret = MQTTClient_create(&g_mqtt_client, SERVER_URI, CLIENT_ID,
                            MQTTCLIENT_PERSISTENCE_NONE, NULL);
    if (ret != MQTTCLIENT_SUCCESS) {
        PRINT("[MQTT] create fail ret:%d\n", ret);
        return ERRCODE_FAIL;
    }

    conn_opts.keepAliveInterval = KEEP_ALIVE_INTERVAL;
    conn_opts.cleansession = 1;
    conn_opts.username = USERNAME;
    conn_opts.password = PASSWORD;

    /* SSL 配置：关闭服务端证书验证（公有 EMQX 不需要客户端证书） */
    static MQTTClient_SSLOptions ssl_opts = MQTTClient_SSLOptions_initializer;
    ssl_opts.enableServerCertAuth = 0;
    conn_opts.ssl = &ssl_opts;

    MQTTClient_setCallbacks(g_mqtt_client, NULL, mqtt_connlost,
                            mqtt_message_arrived, mqtt_delivered);

    ret = MQTTClient_connect(g_mqtt_client, &conn_opts);
    if (ret != MQTTCLIENT_SUCCESS) {
        PRINT("[MQTT] connect fail ret:%d\n", ret);
        MQTTClient_destroy(&g_mqtt_client);
        g_mqtt_client = NULL;
        return ERRCODE_FAIL;
    }

    g_mqtt_connected = 1;
    PRINT("[MQTT] Connected to broker!\n");

    return ERRCODE_SUCC;
}

/* MQTT 任务：WiFi → MQTT → 保持连接 */
void mqtt_init_task(const char *argument)
{
    unused(argument);

    PRINT("[MQTT] task started, connecting WiFi...\n");

    /* 连接 WiFi（阻塞直到成功） */
    wifi_connect();
    PRINT("[MQTT] WiFi connected\n");
    osDelay(DELAY_TIME_MS);

    /* 连接 MQTT Broker */
    if (mqtt_broker_connect() != ERRCODE_SUCC) {
        PRINT("[MQTT] broker connect failed, task exit\n");
        return;
    }

    /* 主循环：保持连接 */
    while (1) {
        osDelay(5000);
    }
}
