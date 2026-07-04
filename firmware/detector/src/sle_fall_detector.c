/**
 * SLE Fall Detection Board (Server 角色)
 * - 广播等待 Collector 连接
 * - 连接后运行 XGBoost 检测并通过 SLE 回传结果
 * - 断连后继续检测，重新广播
 *
 * XGBoost 检测代码与 sle_fall_client.c 中的完全一致
 * SLE 服务端代码参考 sle_one_to_many/sle_server_many/sle_server.c
 */

#include "securec.h"
#include "sle_device_discovery.h"
#include "sle_connection_manager.h"
#include "sle_ssap_server.h"
#include "sle_fall_detector.h"
#include "sle_fall_server_adv.h"

#include "cmsis_os2.h"
#include "soc_osal.h"
#include "app_init.h"
#include "common_def.h"
#include "debug_print.h"
#include "tcxo.h"

#include "xgb_model.h"
#include "5050driver.h"

#define encode2byte_little(_ptr, data)                     \
    do {                                                   \
        *(uint8_t *)((_ptr) + 1) = (uint8_t)((data) >> 8); \
        *(uint8_t *)(_ptr) = (uint8_t)(data);              \
    } while (0)

/* SLE 参数 */
#define SLE_MTU_SIZE_DEFAULT    520
#define UUID_16BIT_LEN          2

/* XGBoost 检测参数（与 client 完全一致） */
#define XGB_TASK_STACK_SIZE     0x2000
#define XGB_TASK_PRIO           (osPriority_t)(17)
#define XGB_SENSOR_WINDOW       6
#define XGB_SENSOR_DIM          6
#define XGB_SENSOR_INTERVAL_MS  1
#define XGB_FALL_LABEL          1
#define XGB_FALL_PROB_TH        0.72f
#define XGB_FALL_EMA_TH         0.58f
#define XGB_FALL_CONSEC_REQUIRED 1U
#define XGB_FALL_G_TH_CENTI     150
#define XGB_FALL_GYRO_TH_CENTI  9000
#define XGB_PROB_EMA_ALPHA      0.45f
#define XGB_RESULT_MSG_LEN      3
#define XGB_EXTREME_G_TH_CENTI     290
#define XGB_EXTREME_GYRO_TH_CENTI  25000
#define XGB_FALL_FAST_PROB_TH      0.68f
#define XGB_FALL_FAST_EMA_TH       0.50f
#define XGB_ALERT_COOLDOWN_MS      2000U
#define XGB_TASKS_XGB_TICKS_PER_MS 24000

/* SLE Server 状态 */
static uint8_t  g_server_id = 0;
static uint16_t g_service_handle = 0;
static uint16_t g_property_handle = 0;
static uint16_t g_conn_id = 0;
static volatile uint8_t g_connected = 0;

/* 检测任务控制 */
static volatile uint8_t g_detect_running = 1;
static osThreadId_t g_detect_task_id = NULL;

/* 传感器数据缓存 */
static Smart_City_MPU6050_Data g_last_sensor_data = {0};

/* ========== XGBoost 检测（与 client 完全一致） ========== */

static int xgb_abs_i32(int v)
{
    return (v < 0) ? -v : v;
}

static uint32_t xgb_ticks_to_ms(uint64_t ticks)
{
    return (uint32_t)(ticks / XGB_TASKS_XGB_TICKS_PER_MS);
}

static uint8_t xgb_fill_sensor_features(float *feature)
{
    Smart_City_MPU6050_Data data = {0};
    uint32_t i;

    if (feature == NULL) {
        return 0;
    }

    for (i = 0; i < XGB_SENSOR_WINDOW; i++) {
        Smart_City_MPU6050_Read_Data(&data);
        feature[i * XGB_SENSOR_DIM + 0] = (float)data.accel[0] / ACCEL_SENSITIVITY_16G;
        feature[i * XGB_SENSOR_DIM + 1] = (float)data.accel[1] / ACCEL_SENSITIVITY_16G;
        feature[i * XGB_SENSOR_DIM + 2] = (float)data.accel[2] / ACCEL_SENSITIVITY_16G;
        feature[i * XGB_SENSOR_DIM + 3] = (float)data.gyro[0] / GYRO_SENSITIVITY_250DPS;
        feature[i * XGB_SENSOR_DIM + 4] = (float)data.gyro[1] / GYRO_SENSITIVITY_250DPS;
        feature[i * XGB_SENSOR_DIM + 5] = (float)data.gyro[2] / GYRO_SENSITIVITY_250DPS;
        osDelay(XGB_SENSOR_INTERVAL_MS);
    }
    g_last_sensor_data = data;
    return 1;
}

/* ========== SLE 发送结果给 Collector ========== */

static errcode_t detector_send_result(uint8_t fall_flag, uint8_t prob_pct, uint8_t consec)
{
    if (!g_connected || g_property_handle == 0) {
        return ERRCODE_FAIL;
    }

    uint8_t result[XGB_RESULT_MSG_LEN];
    result[0] = fall_flag;
    result[1] = prob_pct;
    result[2] = consec;

    ssaps_ntf_ind_t param = {0};
    param.handle = g_property_handle;
    param.type = 0;
    param.value_len = XGB_RESULT_MSG_LEN;
    param.value = osal_vmalloc(XGB_RESULT_MSG_LEN);
    if (param.value == NULL) {
        return ERRCODE_MALLOC;
    }

    if (memcpy_s(param.value, XGB_RESULT_MSG_LEN, result, XGB_RESULT_MSG_LEN) != EOK) {
        osal_vfree(param.value);
        return ERRCODE_MEMCPY;
    }

    errcode_t ret = ssaps_notify_indicate(g_server_id, g_conn_id, &param);
    if (ret != ERRCODE_SUCC) {
        PRINT("[Detector] notify FAIL ret:0x%x conn_id:0x%x handle:0x%x\r\n",
              ret, g_conn_id, g_property_handle);
    }
    osal_vfree(param.value);
    return ret;
}

/* ========== XGBoost 检测主循环 ========== */

static void *xgb_fall_detect_task(void *arg)
{
    unused(arg);
    float sensor_input[XGB_FEATURE_COUNT] = {0};
    uint32_t sample_count = 0;
    uint32_t fall_consec = 0;
    uint32_t last_alert_ms = 0;
    float prob1_ema = 0.0f;

    PRINT("[Detector][XGB] >>> detect task entered <<<\r\n");

    MPU6050_Init();
    PRINT("[Detector][XGB] MPU6050_Init done, ready=%u\r\n", (unsigned)MPU6050_IsReady());

    while (g_detect_running) {
        float p0 = 0.0f;
        float p1 = 0.0f;
        int label = 0;
        uint8_t prob_pct;
        uint8_t fall_flag;
        uint32_t now_ms;
        int g_centi, gyro_centi;
        uint8_t is_fall_model, is_fall_candidate, is_fall_confirmed;
        uint8_t is_in_cooldown, is_extreme_motion, is_fast_fall_candidate;

        if (!xgb_fill_sensor_features(sensor_input)) {
            osDelay(1);
            continue;
        }

        xgb_predict_proba(sensor_input, &p0, &p1);
        label = xgb_predict_label(sensor_input);
        sample_count++;

        now_ms = xgb_ticks_to_ms(uapi_tcxo_get_count());

        g_centi = (int)(MPU6050_Get_Resultant_G(&g_last_sensor_data) * 100.0f);
        gyro_centi = (int)(MPU6050_Get_Resultant_Gyro(&g_last_sensor_data) * 100.0f);

        prob1_ema = prob1_ema * (1.0f - XGB_PROB_EMA_ALPHA) + p1 * XGB_PROB_EMA_ALPHA;

        is_fall_model = (label == XGB_FALL_LABEL) ? 1U : 0U;
        is_extreme_motion = ((g_centi >= XGB_EXTREME_G_TH_CENTI) ||
            (gyro_centi >= XGB_EXTREME_GYRO_TH_CENTI)) ? 1U : 0U;
        is_fast_fall_candidate = ((is_fall_model != 0U) &&
            (p1 >= XGB_FALL_FAST_PROB_TH) &&
            (is_extreme_motion != 0U)) ? 1U : 0U;
        is_fall_candidate = (((is_fall_model != 0U) && (p1 >= XGB_FALL_PROB_TH)) ||
            (is_fast_fall_candidate != 0U)) &&
            ((g_centi >= XGB_FALL_G_TH_CENTI) || (gyro_centi >= XGB_FALL_GYRO_TH_CENTI));

        if (is_fall_candidate != 0U) {
            if (fall_consec < XGB_FALL_CONSEC_REQUIRED) {
                fall_consec++;
            }
        } else if (fall_consec > 0) {
            fall_consec--;
        }

        is_in_cooldown = ((now_ms - last_alert_ms) < XGB_ALERT_COOLDOWN_MS) ? 1U : 0U;

        is_fall_confirmed = (((fall_consec >= XGB_FALL_CONSEC_REQUIRED) &&
            (prob1_ema >= XGB_FALL_EMA_TH)) ||
            ((is_fast_fall_candidate != 0U) && (prob1_ema >= XGB_FALL_FAST_EMA_TH))) &&
            (is_in_cooldown == 0U);

        fall_flag = (is_fall_confirmed != 0U) ? SLE_RESULT_FALL : SLE_RESULT_NO_FALL;
        prob_pct = (uint8_t)(p1 * 100.0f);
        if (prob_pct > 100) prob_pct = 100;

        /* 摔倒确认后输出并发送给 Collector */
        if (is_fall_confirmed != 0U) {
            PRINT("[Detector] >>> FALL <<< p1=%d.%03d ema=%d.%03d vote=%u\r\n",
                  (int)p1, xgb_abs_i32((int)((p1 - (float)((int)p1)) * 1000.0f)),
                  (int)prob1_ema, xgb_abs_i32((int)((prob1_ema - (float)((int)prob1_ema)) * 1000.0f)),
                  fall_consec);
            detector_send_result(fall_flag, prob_pct, (uint8_t)fall_consec);
        } else if (g_connected && (sample_count % 30 == 0)) {
            /* 每30次检测（约4秒）发送一次心跳 */
            detector_send_result(fall_flag, prob_pct, (uint8_t)fall_consec);
        }

        if (is_fall_confirmed != 0U) {
            last_alert_ms = now_ms;
            fall_consec = 0;
        }

        osDelay(1);
    }

    PRINT("[Detector][XGB] detect task stopped\r\n");
    g_detect_task_id = NULL;
    return NULL;
}

static void start_detect_task(void)
{
    if (g_detect_task_id != NULL) {
        return;
    }
    g_detect_running = 1;
    osThreadAttr_t attr = {0};
    attr.name = "xgb_fall_det";
    attr.attr_bits = 0U;
    attr.cb_mem = NULL;
    attr.cb_size = 0U;
    attr.stack_mem = NULL;
    attr.stack_size = XGB_TASK_STACK_SIZE;
    attr.priority = XGB_TASK_PRIO;
    g_detect_task_id = osThreadNew((osThreadFunc_t)xgb_fall_detect_task, NULL, &attr);
    PRINT("[Detector] detect task created\r\n");
}

/* ========== SLE Server 回调 ========== */

/* SSAP Server 回调：接收 Collector 下发的指令 */
static void example_ssaps_read_request_cbk(uint8_t server_id, uint16_t conn_id,
                                           ssaps_req_read_cb_t *read_cb_para, errcode_t status)
{
    unused(server_id);
    unused(conn_id);
    unused(read_cb_para);
    unused(status);
}

static void example_ssaps_write_request_cbk(uint8_t server_id, uint16_t conn_id,
                                            ssaps_req_write_cb_t *write_cb_para, errcode_t status)
{
    unused(server_id);
    unused(conn_id);
    PRINT("[Detector] write req len:%u status:0x%x\r\n", write_cb_para->length, status);

    if (status == ERRCODE_SUCC && write_cb_para->length >= 1) {
        if (write_cb_para->value[0] == SLE_CMD_STOP_DETECT) {
            g_detect_running = 0;
            PRINT("[Detector] STOP_DETECT received\r\n");
        }
    }
}

static void example_ssaps_mtu_changed_cbk(uint8_t server_id, uint16_t conn_id,
                                          ssap_exchange_info_t *mtu_size, errcode_t status)
{
    unused(server_id);
    unused(conn_id);
    unused(mtu_size);
    unused(status);
}

static void example_ssaps_start_service_cbk(uint8_t server_id, uint16_t handle, errcode_t status)
{
    PRINT("[Detector] start service server_id:0x%x handle:0x%x status:0x%x\r\n",
          server_id, handle, status);
}

static errcode_t example_ssaps_register_cbks(void)
{
    ssaps_callbacks_t ssaps_cbk = {0};
    ssaps_cbk.start_service_cb = example_ssaps_start_service_cbk;
    ssaps_cbk.mtu_changed_cb = example_ssaps_mtu_changed_cbk;
    ssaps_cbk.read_request_cb = example_ssaps_read_request_cbk;
    ssaps_cbk.write_request_cb = example_ssaps_write_request_cbk;
    return ssaps_register_callbacks(&ssaps_cbk);
}

/* 连接回调 */
static void example_sle_connect_state_changed_cbk(uint16_t conn_id, const sle_addr_t *addr,
                                                   sle_acb_state_t conn_state,
                                                   sle_pair_state_t pair_state,
                                                   sle_disc_reason_t disc_reason)
{
    PRINT("[Detector] conn state conn_id:0x%x state:0x%x pair:0x%x disc:0x%x\r\n",
          conn_id, conn_state, pair_state, disc_reason);
    PRINT("[Detector] addr:%02x:**:**:**:%02x:%02x\r\n",
          addr->addr[0], addr->addr[4], addr->addr[5]);

    if (conn_state == SLE_ACB_STATE_CONNECTED) {
        g_conn_id = conn_id;
        g_connected = 1;
        /* 确保 MTU 协商：无论配对状态如何都设置 SSAP info */
        ssap_exchange_info_t info = {0};
        info.mtu_size = SLE_MTU_SIZE_DEFAULT;
        info.version = 1;
        ssaps_set_info(g_server_id, &info);
    } else if (conn_state == SLE_ACB_STATE_DISCONNECTED) {
        g_connected = 0;
        /* g_property_handle 不清零——服务仍注册，handle 有效 */
        sle_start_announce(SLE_ADV_HANDLE_DEFAULT);
        PRINT("[Detector] disconnected, re-advertising\r\n");
    }
}

static void example_sle_pair_complete_cbk(uint16_t conn_id, const sle_addr_t *addr, errcode_t status)
{
    unused(addr);
    PRINT("[Detector] pair complete conn_id:0x%x status:0x%x\r\n", conn_id, status);

    if (status == ERRCODE_SUCC) {
        /* 与 demo 一致：触发 MTU 协商 */
        ssap_exchange_info_t info = {0};
        info.mtu_size = SLE_MTU_SIZE_DEFAULT;
        info.version = 1;
        ssaps_set_info(g_server_id, &info);
    }
}

static errcode_t example_sle_conn_register_cbks(void)
{
    sle_connection_callbacks_t conn_cbks = {0};
    conn_cbks.connect_state_changed_cb = example_sle_connect_state_changed_cbk;
    conn_cbks.pair_complete_cb = example_sle_pair_complete_cbk;
    return sle_connection_register_callbacks(&conn_cbks);
}

/* ========== SLE Server 服务注册 ========== */

static uint8_t sle_uuid_base[] = {0x37, 0xBE, 0xA8, 0x80, 0xFC, 0x70, 0x11, 0xEA,
                                  0xB7, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

static void example_sle_uuid_set_base(sle_uuid_t *out)
{
    (void)memcpy_s(out->uuid, SLE_UUID_LEN, sle_uuid_base, SLE_UUID_LEN);
    out->len = UUID_16BIT_LEN;
}

static void example_sle_uuid_setu2(uint16_t u2, sle_uuid_t *out)
{
    example_sle_uuid_set_base(out);
    out->len = UUID_16BIT_LEN;
    encode2byte_little(&out->uuid[14], u2);
}

static errcode_t example_sle_server_service_add(void)
{
    sle_uuid_t service_uuid = {0};
    example_sle_uuid_setu2(SLE_UUID_SERVER_SERVICE, &service_uuid);
    errcode_t ret = ssaps_add_service_sync(g_server_id, &service_uuid, true, &g_service_handle);
    if (ret != ERRCODE_SUCC) {
        PRINT("[Detector] add service fail 0x%x\r\n", ret);
        return ERRCODE_FAIL;
    }
    PRINT("[Detector] service_handle: %u\r\n", g_service_handle);
    return ERRCODE_SUCC;
}

static errcode_t example_sle_server_property_add(void)
{
    ssaps_property_info_t property = {0};
    ssaps_desc_info_t descriptor = {0};
    uint8_t ntf_value[] = {0x01, 0x0};

    property.permissions = SSAP_PERMISSION_READ | SSAP_PERMISSION_WRITE;
    example_sle_uuid_setu2(SLE_UUID_SERVER_PROPERTY, &property.uuid);
    property.value = osal_vmalloc(sizeof(uint8_t) * 6);
    property.operate_indication = SSAP_OPERATE_INDICATION_BIT_READ | SSAP_OPERATE_INDICATION_BIT_NOTIFY;
    if (property.value == NULL) {
        return ERRCODE_MALLOC;
    }
    memset_s(property.value, 6, 0, 6);

    errcode_t ret = ssaps_add_property_sync(g_server_id, g_service_handle, &property, &g_property_handle);
    if (ret != ERRCODE_SUCC) {
        PRINT("[Detector] add property fail 0x%x\r\n", ret);
        osal_vfree(property.value);
        return ERRCODE_FAIL;
    }
    PRINT("[Detector] property_handle: %u\r\n", g_property_handle);

    descriptor.permissions = SSAP_PERMISSION_READ | SSAP_PERMISSION_WRITE;
    descriptor.operate_indication = SSAP_OPERATE_INDICATION_BIT_READ | SSAP_OPERATE_INDICATION_BIT_WRITE;
    descriptor.type = SSAP_DESCRIPTOR_USER_DESCRIPTION;
    descriptor.value = ntf_value;
    descriptor.value_len = sizeof(ntf_value);

    ret = ssaps_add_descriptor_sync(g_server_id, g_service_handle, g_property_handle, &descriptor);
    if (ret != ERRCODE_SUCC) {
        PRINT("[Detector] add descriptor fail 0x%x\r\n", ret);
        osal_vfree(property.value);
        return ERRCODE_FAIL;
    }

    osal_vfree(property.value);
    return ERRCODE_SUCC;
}

static errcode_t example_sle_server_add(void)
{
    sle_uuid_t app_uuid = {0};
    app_uuid.len = sizeof(uint8_t) * 2;

    ssaps_register_server(&app_uuid, &g_server_id);

    if (example_sle_server_service_add() != ERRCODE_SUCC) {
        ssaps_unregister_server(g_server_id);
        return ERRCODE_FAIL;
    }

    if (example_sle_server_property_add() != ERRCODE_SUCC) {
        ssaps_unregister_server(g_server_id);
        return ERRCODE_FAIL;
    }

    PRINT("[Detector] server_id:0x%x service:0x%x property:0x%x\r\n",
          g_server_id, g_service_handle, g_property_handle);

    errcode_t ret = ssaps_start_service(g_server_id, g_service_handle);
    if (ret != ERRCODE_SUCC) {
        PRINT("[Detector] start service fail 0x%x\r\n", ret);
        return ERRCODE_FAIL;
    }
    return ERRCODE_SUCC;
}

/* ========== SLE Server 主任务 ========== */

#define DETECTOR_SLE_TASK_PRIO   24
#define DETECTOR_SLE_STACK_SIZE  0x2000

static int detector_sle_task(const char *arg)
{
    unused(arg);

    (void)osal_msleep(5000);
    PRINT("[Detector] SLE task starting\r\n");

    if (enable_sle() != ERRCODE_SUCC) {
        PRINT("[Detector] enable SLE fail\r\n");
        return -1;
    }

    if (example_sle_conn_register_cbks() != ERRCODE_SUCC) {
        PRINT("[Detector] conn register fail\r\n");
        return -1;
    }

    if (example_ssaps_register_cbks() != ERRCODE_SUCC) {
        PRINT("[Detector] ssaps register fail\r\n");
        return -1;
    }

    if (example_sle_server_add() != ERRCODE_SUCC) {
        PRINT("[Detector] server add fail\r\n");
        return -1;
    }

    /* 设置广播参数、地址、名称，然后开始广播 */
    if (example_sle_server_adv_init() != ERRCODE_SUCC) {
        PRINT("[Detector] adv init fail\r\n");
        return -1;
    }
    PRINT("[Detector] advertising, waiting for collector...\r\n");

    return 0;
}

/* ========== 入口 ========== */

void sle_fall_detector_entry(void)
{
    osal_task *task_handle = NULL;

    PRINT("[Detector] >>> ENTRY <<<\r\n");

    /* 启动 XGBoost 检测任务（立即开始，不等 SLE 连接） */
    start_detect_task();

    /* 启动 SLE Server 任务 */
    osal_kthread_lock();
    task_handle = osal_kthread_create((osal_kthread_handler)detector_sle_task, 0,
                                      "DetectorSleTask", DETECTOR_SLE_STACK_SIZE);
    if (task_handle != NULL) {
        osal_kthread_set_priority(task_handle, DETECTOR_SLE_TASK_PRIO);
        osal_kfree(task_handle);
    }
    osal_kthread_unlock();
}
