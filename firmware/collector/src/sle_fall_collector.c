/**
 * SLE Fall Detection Collector (Client 角色)
 * - 扫描并连接多个检测板 (Server)
 * - 接收各检测板的摔倒检测结果
 * - 通过串口输出 + MQTT 上报
 *
 * 多连接管理参考 sle_one_to_many/sle_client_one/sle_client.c
 */

#include "securec.h"
#include "sle_device_discovery.h"
#include "sle_connection_manager.h"
#include "sle_ssap_client.h"
#include "sle_fall_collector.h"
#include "sle_fall_mqtt.h"

#include "cmsis_os2.h"
#include "soc_osal.h"
#include "app_init.h"
#include "common_def.h"
#include "debug_print.h"

/* SLE 参数 */
#define SLE_MTU_SIZE_DEFAULT    520
#define SLE_SEEK_INTERVAL_DEFAULT 100
#define SLE_SEEK_WINDOW_DEFAULT   100
#define UUID_16BIT_LEN  2

#define RESULT_MSG_LEN  3

/* 检测板名称标识（与检测板广播一致） */
#define DETECTOR_NAME "SLE_FALL_SERVE"

/* ========== 每个检测板的连接状态 ========== */

typedef struct {
    uint16_t conn_id;
    uint16_t property_handle;
    uint8_t  connected;
    uint8_t  mac[SLE_ADDR_LEN];
    ssapc_find_service_result_t find_service_result;
} detector_conn_t;

static detector_conn_t g_detectors[MAX_DETECTORS] = {0};
static uint8_t g_detector_count = 0;

/* 扫描状态 */
static sle_announce_seek_callbacks_t g_seek_cbk = {0};
static sle_connection_callbacks_t g_connect_cbk = {0};
static ssapc_callbacks_t g_ssapc_cbk = {0};
static sle_addr_t g_scan_target_addr = {0};
static uint8_t g_scanning = 0;
static uint8_t g_connecting = 0;

/* ========== 工具函数 ========== */

/* 根据 conn_id 查找 detector slot，找不到返回 -1 */
static int find_detector_slot(uint16_t conn_id)
{
    for (uint8_t i = 0; i < g_detector_count; i++) {
        if (g_detectors[i].conn_id == conn_id && g_detectors[i].connected) {
            return i;
        }
    }
    return -1;
}

/* 分配新 slot，返回 slot index，满返回 -1 */
static int alloc_detector_slot(uint16_t conn_id)
{
    if (g_detector_count >= MAX_DETECTORS) {
        return -1;
    }
    uint8_t idx = g_detector_count;
    memset_s(&g_detectors[idx], sizeof(detector_conn_t), 0, sizeof(detector_conn_t));
    g_detectors[idx].conn_id = conn_id;
    g_detectors[idx].connected = 1;
    g_detector_count++;
    return idx;
}

/* 释放 slot（断连时调用） */
static void free_detector_slot(uint16_t conn_id)
{
    for (uint8_t i = 0; i < g_detector_count; i++) {
        if (g_detectors[i].conn_id == conn_id) {
            memset_s(&g_detectors[i], sizeof(detector_conn_t), 0, sizeof(detector_conn_t));
            /* 把后面的 slot 前移 */
            for (uint8_t j = i; j < g_detector_count - 1; j++) {
                g_detectors[j] = g_detectors[j + 1];
            }
            memset_s(&g_detectors[g_detector_count - 1], sizeof(detector_conn_t), 0, sizeof(detector_conn_t));
            g_detector_count--;
            PRINT("[Collector] detector removed, count=%u\r\n", g_detector_count);
            return;
        }
    }
}

/* 解析并输出摔倒结果 */
static void parse_and_output(uint16_t conn_id, const uint8_t *data, uint16_t len)
{
    if (len < RESULT_MSG_LEN) {
        return;
    }

    uint8_t fall_flag = data[0];
    uint8_t prob_pct = data[1];
    uint8_t consec = data[2];

    /* 找到 detector slot 确定 ID 和 MAC */
    int slot = find_detector_slot(conn_id);
    uint8_t detector_id = (slot >= 0) ? (uint8_t)slot : 0xFF;

    if (detector_id != 0xFF) {
        PRINT("[Collector][Detector%u] %s prob=%u%% vote=%u mac:%02x:%02x:%02x:%02x:%02x:%02x\r\n",
              detector_id,
              fall_flag == SLE_RESULT_FALL ? ">>> FALL <<<" : "NO_FALL",
              prob_pct, consec,
              g_detectors[detector_id].mac[0], g_detectors[detector_id].mac[1],
              g_detectors[detector_id].mac[2], g_detectors[detector_id].mac[3],
              g_detectors[detector_id].mac[4], g_detectors[detector_id].mac[5]);
    }

    /* 摔倒时上报 MQTT 云平台（携带检测板 MAC 地址） */
    if (fall_flag == SLE_RESULT_FALL) {
        const uint8_t *mac = (slot >= 0) ? g_detectors[slot].mac : NULL;
        mqtt_publish_fall(fall_flag, prob_pct, consec, mac);
    }
}

/* ========== 前向声明 ========== */
static void register_seek_cbks(void);
static void register_connect_cbks(void);
static void register_ssapc_cbks(void);
static void collector_start_scan(void);
static void sle_collector_init(void);

static void seek_disable_cbk(errcode_t status)
{
    PRINT("[Collector] seek_disable status:0x%x connecting:%u count:%u\r\n",
          status, g_connecting, g_detector_count);
    if (status == ERRCODE_SUCC) {
        /* 与 demo 一致：扫描停止后直接连接目标设备 */
        sle_connect_remote_device(&g_scan_target_addr);
    }
}

static void seek_result_cbk(sle_seek_result_info_t *seek_result_data)
{
    if (seek_result_data == NULL) {
        PRINT("[Collector] seek_result NULL\r\n");
        return;
    }

    if (g_connecting || g_detector_count >= MAX_DETECTORS) {
        return;
    }

    PRINT("[Collector] found device addr:%02x***%02x%02x rssi:%d\r\n",
          seek_result_data->addr.addr[0],
          seek_result_data->addr.addr[4],
          seek_result_data->addr.addr[5],
          seek_result_data->rssi);

    (void)memcpy_s(&g_scan_target_addr, sizeof(sle_addr_t),
                    &seek_result_data->addr, sizeof(sle_addr_t));
    g_connecting = 1;
    sle_stop_seek();
}

static void enable_cbk(errcode_t status)
{
    PRINT("[Collector] enable_cbk status:0x%x\r\n", status);
    if (status == ERRCODE_SUCC) {
        /* 与 demo 完全一致：调用 init 函数（内部包含 register + enable_sle） */
        sle_collector_init();
        collector_start_scan();
    }
}

static void collector_start_scan(void)
{
    sle_seek_param_t param = {0};
    param.own_addr_type = 0;
    param.filter_duplicates = 0;
    param.seek_filter_policy = 0;
    param.seek_phys = 1;
    param.seek_type[0] = 1; /* ACTIVE scan，与 demo 一致 */
    param.seek_interval[0] = SLE_SEEK_INTERVAL_DEFAULT;
    param.seek_window[0] = SLE_SEEK_WINDOW_DEFAULT;
    g_scanning = 1;
    sle_set_seek_param(&param);
    errcode_t ret = sle_start_seek();
    PRINT("[Collector] sle_start_seek ret:0x%x\r\n", ret);
    PRINT("[Collector] scanning for detectors...\r\n");
}

/* ========== 连接回调 ========== */

static void connect_state_cbk(uint16_t conn_id, const sle_addr_t *addr,
                               sle_acb_state_t conn_state,
                               sle_pair_state_t pair_state,
                               sle_disc_reason_t disc_reason)
{
    unused(pair_state);
    unused(disc_reason);

    if (conn_state == SLE_ACB_STATE_CONNECTED) {
        int slot = alloc_detector_slot(conn_id);
        if (slot >= 0) {
            memcpy_s(g_detectors[slot].mac, SLE_ADDR_LEN, addr->addr, SLE_ADDR_LEN);
        }
        ssap_exchange_info_t info = {0};
        info.mtu_size = SLE_MTU_SIZE_DEFAULT;
        info.version = 1;
        ssapc_exchange_info_req(1, conn_id, &info);
        PRINT("[Collector] connected, slot count=%u\r\n", g_detector_count);
    } else if (conn_state == SLE_ACB_STATE_DISCONNECTED) {
        free_detector_slot(conn_id);
        g_connecting = 0;
        if (g_detector_count < MAX_DETECTORS) {
            collector_start_scan();
        }
    }
    /* 与 demo 一致：无条件调用 sle_start_seek */
    sle_start_seek();
}

static void pair_complete_cbk(uint16_t conn_id, const sle_addr_t *addr, errcode_t status)
{
    unused(addr);
    PRINT("[Collector] pair complete conn_id:0x%x status:0x%x\r\n", conn_id, status);

    if (status == ERRCODE_SUCC) {
        /* MTU 交换 */
        ssap_exchange_info_t info = {0};
        info.mtu_size = SLE_MTU_SIZE_DEFAULT;
        info.version = 1;
        ssapc_exchange_info_req(0, conn_id, &info);
    }
}

/* ========== SSAP 客户端回调 ========== */

/* MTU 交换完成 → 发现服务 */
static void exchange_info_cbk(uint8_t client_id, uint16_t conn_id,
                               ssap_exchange_info_t *param, errcode_t status)
{
    unused(client_id);
    unused(param);
    PRINT("[Collector] exchange mtu conn_id:0x%x status:0x%x\r\n", conn_id, status);

    if (status == ERRCODE_SUCC) {
        ssapc_find_structure_param_t find_param = {0};
        find_param.type = SSAP_FIND_TYPE_PRIMARY_SERVICE;
        find_param.start_hdl = 1;
        find_param.end_hdl = 0xFFFF;
        ssapc_find_structure(0, conn_id, &find_param);
    }
}

/* 发现服务 → 发现属性 */
static void find_structure_cbk(uint8_t client_id, uint16_t conn_id,
                                ssapc_find_service_result_t *service, errcode_t status)
{
    unused(client_id);
    PRINT("[Collector] find service conn_id:0x%x start:0x%04x end:0x%04x status:0x%x\r\n",
          conn_id, service->start_hdl, service->end_hdl, status);

    if (status == ERRCODE_SUCC) {
        int slot = find_detector_slot(conn_id);
        if (slot >= 0) {
            g_detectors[slot].find_service_result.start_hdl = service->start_hdl;
            g_detectors[slot].find_service_result.end_hdl = service->end_hdl;
            (void)memcpy_s(&g_detectors[slot].find_service_result.uuid,
                            sizeof(sle_uuid_t), &service->uuid, sizeof(sle_uuid_t));
        }

        /* 在服务范围内发现属性 */
        ssapc_find_structure_param_t find_prop = {0};
        find_prop.type = SSAP_FIND_TYPE_PROPERTY;
        find_prop.start_hdl = service->start_hdl;
        find_prop.end_hdl = service->end_hdl;
        ssapc_find_structure(0, conn_id, &find_prop);
    }
}

/* 发现属性完成 → 保存 property handle */
static void find_property_cbk(uint8_t client_id, uint16_t conn_id,
                               ssapc_find_property_result_t *property, errcode_t status)
{
    unused(client_id);
    PRINT("[Collector] find property conn_id:0x%x handle:0x%x status:0x%x\r\n",
          conn_id, property->handle, status);

    if (status == ERRCODE_SUCC) {
        int slot = find_detector_slot(conn_id);
        if (slot >= 0) {
            g_detectors[slot].property_handle = property->handle;
            PRINT("[Collector] Detector%u property_handle=0x%x\r\n", slot, property->handle);
        }
    }
}

static void find_structure_cmp_cbk(uint8_t client_id, uint16_t conn_id,
                                    ssapc_find_structure_result_t *structure_result,
                                    errcode_t status)
{
    unused(client_id);
    unused(structure_result);
    PRINT("[Collector] find structure cmp conn_id:0x%x status:0x%x\r\n", conn_id, status);
}

static void write_cfm_cbk(uint8_t client_id, uint16_t conn_id,
                            ssapc_write_result_t *write_result, errcode_t status)
{
    unused(client_id);
    unused(conn_id);
    unused(write_result);
    unused(status);
}

static void read_cfm_cbk(uint8_t client_id, uint16_t conn_id,
                           ssapc_handle_value_t *read_data, errcode_t status)
{
    unused(client_id);
    unused(conn_id);
    unused(read_data);
    unused(status);
}

/* 收到检测板的通知（摔倒结果） */
static void notification_cbk(uint8_t client_id, uint16_t conn_id,
                              ssapc_handle_value_t *data, errcode_t status)
{
    unused(client_id);
    PRINT("[Collector] notification conn_id:0x%x len:%u status:0x%x\r\n",
          conn_id, data->data_len, status);

    if (status == ERRCODE_SUCC) {
        parse_and_output(conn_id, data->data, data->data_len);
    }
}

static void indication_cbk(uint8_t client_id, uint16_t conn_id,
                            ssapc_handle_value_t *data, errcode_t status)
{
    unused(client_id);
    unused(conn_id);
    unused(data);
    unused(status);
}

/* ========== 注册回调 ========== */

static void seek_enable_cbk(errcode_t status)
{
    PRINT("[Collector] seek_enable status:0x%x\r\n", status);
}

static void register_seek_cbks(void)
{
    memset_s(&g_seek_cbk, sizeof(sle_announce_seek_callbacks_t), 0,
             sizeof(sle_announce_seek_callbacks_t));
    g_seek_cbk.sle_enable_cb = enable_cbk;
    g_seek_cbk.seek_enable_cb = seek_enable_cbk;
    g_seek_cbk.seek_disable_cb = seek_disable_cbk;
    g_seek_cbk.seek_result_cb = seek_result_cbk;
}

static void register_connect_cbks(void)
{
    memset_s(&g_connect_cbk, sizeof(sle_connection_callbacks_t), 0,
             sizeof(sle_connection_callbacks_t));
    g_connect_cbk.connect_state_changed_cb = connect_state_cbk;
    g_connect_cbk.pair_complete_cb = pair_complete_cbk;
}

static void register_ssapc_cbks(void)
{
    memset_s(&g_ssapc_cbk, sizeof(ssapc_callbacks_t), 0, sizeof(ssapc_callbacks_t));
    g_ssapc_cbk.exchange_info_cb = exchange_info_cbk;
    g_ssapc_cbk.find_structure_cb = find_structure_cbk;
    g_ssapc_cbk.find_structure_cmp_cb = find_structure_cmp_cbk;
    g_ssapc_cbk.ssapc_find_property_cbk = find_property_cbk;
    g_ssapc_cbk.write_cfm_cb = write_cfm_cbk;
    g_ssapc_cbk.read_cfm_cb = read_cfm_cbk;
    g_ssapc_cbk.notification_cb = notification_cbk;
    g_ssapc_cbk.indication_cb = indication_cbk;
}

/* ========== 初始化（与 demo 的 sle_uart_client_init 完全一致） ========== */

static void sle_collector_init(void)
{
    (void)osal_msleep(1000); /* 与 demo 一致：延时1s */
    PRINT("[Collector] init: registering callbacks\r\n");
    register_seek_cbks();
    register_connect_cbks();
    register_ssapc_cbks();
    sle_announce_seek_register_callbacks(&g_seek_cbk);
    sle_connection_register_callbacks(&g_connect_cbk);
    ssapc_register_callbacks(&g_ssapc_cbk);
    if (enable_sle() != ERRCODE_SUCC) {
        PRINT("[Collector] enable_sle fail in init\r\n");
    }
}

/* ========== SLE 主任务 ========== */

#define COLLECTOR_SLE_TASK_PRIO   24
#define COLLECTOR_SLE_STACK_SIZE  0x2000

static int collector_sle_task(const char *arg)
{
    unused(arg);
    /* 与 demo 一致：直接调用 init 函数，内部包含 register + enable_sle */
    sle_collector_init();
    return 0;
}

/* ========== 入口 ========== */

void sle_collector_entry(void)
{
    osal_task *task_handle = NULL;

    PRINT("[Collector] >>> ENTRY <<<\r\n");

    osal_kthread_lock();
    /* SLE 收集任务 */
    task_handle = osal_kthread_create((osal_kthread_handler)collector_sle_task, 0,
                                      "CollectorSleTask", COLLECTOR_SLE_STACK_SIZE);
    if (task_handle != NULL) {
        osal_kthread_set_priority(task_handle, COLLECTOR_SLE_TASK_PRIO);
        osal_kfree(task_handle);
    }
    /* MQTT 云平台任务 */
    task_handle = osal_kthread_create((osal_kthread_handler)mqtt_init_task, 0,
                                      "MqttTask", MQTT_TASK_STACK_SIZE);
    if (task_handle != NULL) {
        osal_kthread_set_priority(task_handle, MQTT_TASK_PRIO);
        osal_kfree(task_handle);
    }
    osal_kthread_unlock();
}
