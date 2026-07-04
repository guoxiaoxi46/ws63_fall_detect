#include "5050driver.h"

#include "gpio.h"
#include "i2c.h"
#include "math.h"
#include "osal_debug.h"
#include "pinctrl.h"
#include "soc_osal.h"

#define EVAL_I2Cx_TIMEOUT_MAX 3000
#define CONFIG_I2C_MASTER_BUS_ID 1
#define MPU_I2C_SCL_MASTER_PIN 16
#define MPU_I2C_SDA_MASTER_PIN 15
#define MPU_I2C_MASTER_PIN_MODE 2
#define MPU_I2C_MASTER_ADDR 0x0
#define MPU_I2C_SET_BANDRATE 400000

#define MPU6050_GYRO_OUT 0x43
#define MPU6050_ACC_OUT 0x3B
#define MPU6050_ADDRESS_AD0_LOW 0x68
#define MPU6050_RA_CONFIG 0x1A
#define MPU6050_RA_GYRO_CONFIG 0x1B
#define MPU6050_RA_ACCEL_CONFIG 0x1C
#define MPU6050_RA_FF_THR 0x1D
#define MPU6050_RA_FF_DUR 0x1E
#define MPU6050_RA_MOT_THR 0x1F
#define MPU6050_RA_MOT_DUR 0x20
#define MPU6050_RA_ZRMOT_THR 0x21
#define MPU6050_RA_ZRMOT_DUR 0x22
#define MPU6050_RA_FIFO_EN 0x23
#define MPU6050_RA_INT_PIN_CFG 0x37
#define MPU6050_RA_INT_ENABLE 0x38
#define MPU6050_RA_TEMP_OUT_H 0x41
#define MPU6050_RA_USER_CTRL 0x6A
#define MPU6050_RA_PWR_MGMT_1 0x6B
#define MPU6050_RA_WHO_AM_I 0x75

#define LED_SW1_GPIO 2
#define LED_SW2_GPIO 3

static uint32_t g_i2c_timeout = EVAL_I2Cx_TIMEOUT_MAX;
static uint8_t g_i2c_inited = 0;
static uint8_t g_mpu_ready = 0;
static uint32_t g_i2c_fail_count = 0;

void MPU6050_WriteReg(uint8_t reg_add, uint8_t reg_dat);
void MPU6050_ReadData(uint8_t reg_add, unsigned char *read_buf, uint8_t num);

static void MPU6050_I2C_Init(void)
{
    if (g_i2c_inited != 0U) {
        return;
    }

    uapi_pin_set_mode(MPU_I2C_SCL_MASTER_PIN, MPU_I2C_MASTER_PIN_MODE);
    uapi_pin_set_mode(MPU_I2C_SDA_MASTER_PIN, MPU_I2C_MASTER_PIN_MODE);
    if (uapi_i2c_master_init(CONFIG_I2C_MASTER_BUS_ID, MPU_I2C_SET_BANDRATE, MPU_I2C_MASTER_ADDR) != 0) {
        osal_printk("[XGBoost][SENSOR] I2C init failed\n");
        return;
    }
    g_i2c_inited = 1;
}

static void Motion_Interrupt(void)
{
    MPU6050_WriteReg(MPU6050_RA_MOT_THR, 0x03);
    MPU6050_WriteReg(MPU6050_RA_MOT_DUR, 0x14);
}

static void Init_LED(void)
{
    uapi_pin_set_mode(LED_SW1_GPIO, HAL_PIO_FUNC_GPIO);
    uapi_gpio_set_dir(LED_SW1_GPIO, GPIO_DIRECTION_OUTPUT);
    uapi_gpio_set_val(LED_SW1_GPIO, GPIO_LEVEL_LOW);

    uapi_pin_set_mode(LED_SW2_GPIO, HAL_PIO_FUNC_GPIO);
    uapi_gpio_set_dir(LED_SW2_GPIO, GPIO_DIRECTION_OUTPUT);
    uapi_gpio_set_val(LED_SW2_GPIO, GPIO_LEVEL_LOW);
}

void MPU6050_WriteReg(uint8_t reg_add, uint8_t reg_dat)
{
    i2c_data_t data = {0};
    uint8_t tx_buff[2] = {reg_add, reg_dat};
    data.send_buf = tx_buff;
    data.send_len = 2;
    if (uapi_i2c_master_write(CONFIG_I2C_MASTER_BUS_ID, MPU6050_ADDRESS_AD0_LOW, &data) != 0) {
        g_i2c_fail_count++;
        if ((g_i2c_fail_count % 10U) == 1U) {
            osal_printk("[XGBoost][SENSOR] MPU6050 write reg failed, cnt=%u\n", g_i2c_fail_count);
        }
    }
}

void MPU6050_ReadData(uint8_t reg_add, unsigned char *read_buf, uint8_t num)
{
    i2c_data_t write_read = {0};
    uint8_t tx_buff[1] = {reg_add};
    write_read.send_buf = tx_buff;
    write_read.send_len = 1;
    write_read.receive_buf = read_buf;
    write_read.receive_len = num;
    if (uapi_i2c_master_write(CONFIG_I2C_MASTER_BUS_ID, MPU6050_ADDRESS_AD0_LOW, &write_read) != 0) {
        g_i2c_fail_count++;
        if ((g_i2c_fail_count % 10U) == 1U) {
            osal_printk("[XGBoost][SENSOR] MPU6050 set read addr failed, cnt=%u\n", g_i2c_fail_count);
        }
        return;
    }
    if (uapi_i2c_master_read(CONFIG_I2C_MASTER_BUS_ID, MPU6050_ADDRESS_AD0_LOW, &write_read) != 0) {
        g_i2c_fail_count++;
        if ((g_i2c_fail_count % 10U) == 1U) {
            osal_printk("[XGBoost][SENSOR] MPU6050 read failed, cnt=%u\n", g_i2c_fail_count);
        }
        return;
    }
    if (g_i2c_fail_count != 0U) {
        g_i2c_fail_count = 0;
    }
    (void)g_i2c_timeout;
}

void MPU6050_Init(void)
{
    MPU6050_I2C_Init();
    if (g_i2c_inited == 0U) {
        g_mpu_ready = 0;
        return;
    }
    osal_msleep(1000);
    MPU6050_WriteReg(MPU6050_RA_PWR_MGMT_1, 0x80);
    osal_msleep(100);
    MPU6050_WriteReg(MPU6050_RA_PWR_MGMT_1, 0x00);
    MPU6050_WriteReg(MPU6050_RA_INT_ENABLE, 0x00);
    MPU6050_WriteReg(MPU6050_RA_USER_CTRL, 0x00);
    MPU6050_WriteReg(MPU6050_RA_FIFO_EN, 0x00);
    MPU6050_WriteReg(MPU6050_RA_INT_PIN_CFG, 0x80);
    Motion_Interrupt();
    MPU6050_WriteReg(MPU6050_RA_CONFIG, 0x04);
    MPU6050_WriteReg(MPU6050_RA_ACCEL_CONFIG, 0x1C);
    MPU6050_WriteReg(MPU6050_RA_GYRO_CONFIG, 0x00);
    MPU6050_WriteReg(MPU6050_RA_INT_PIN_CFG, 0x1C);
    MPU6050_WriteReg(MPU6050_RA_INT_ENABLE, 0x40);
    Init_LED();

    g_mpu_ready = MPU6050ReadID();
    if (g_mpu_ready != 0U) {
        osal_printk("[XGBoost][SENSOR] MPU6050 init success\n");
    }
}

uint8_t MPU6050ReadID(void)
{
    unsigned char re = 0;
    MPU6050_ReadData(MPU6050_RA_WHO_AM_I, &re, 1);
    return (re == 0x68) ? 1 : 0;
}

uint8_t MPU6050_IsReady(void)
{
    return g_mpu_ready;
}

void MPU6050ReadAcc(short *accData)
{
    uint8_t buf[6];
    MPU6050_ReadData(MPU6050_ACC_OUT, buf, 6);
    accData[0] = (short)((buf[0] << 8) | buf[1]);
    accData[1] = (short)((buf[2] << 8) | buf[3]);
    accData[2] = (short)((buf[4] << 8) | buf[5]);
}

void MPU6050ReadGyro(short *gyroData)
{
    uint8_t buf[6];
    MPU6050_ReadData(MPU6050_GYRO_OUT, buf, 6);
    gyroData[0] = (short)((buf[0] << 8) | buf[1]);
    gyroData[1] = (short)((buf[2] << 8) | buf[3]);
    gyroData[2] = (short)((buf[4] << 8) | buf[5]);
}

void MPU6050ReadTemp(short *tempData)
{
    uint8_t buf[2];
    MPU6050_ReadData(MPU6050_RA_TEMP_OUT_H, buf, 2);
    *tempData = (short)((buf[0] << 8) | buf[1]);
}

void MPU6050_ReturnTemp(short *temperature)
{
    short raw;
    MPU6050ReadTemp(&raw);
    *temperature = (short)(((double)(raw + 13200)) / 280.0 - 13.0);
}

void Smart_City_MPU6050_Read_Data(Smart_City_MPU6050_Data *readData)
{
    short accel[3];
    short gyro[3];
    short temp;

    if (readData == NULL) {
        return;
    }
    if (MPU6050_IsReady() == 0U && MPU6050ReadID() == 0U) {
        g_mpu_ready = 0;
        return;
    }
    g_mpu_ready = 1;

    MPU6050ReadAcc(accel);
    MPU6050ReadGyro(gyro);
    MPU6050_ReturnTemp(&temp);

    readData->temperature = temp;
    readData->accel[ACCEL_X_AXIS] = accel[ACCEL_X_AXIS];
    readData->accel[ACCEL_Y_AXIS] = accel[ACCEL_Y_AXIS];
    readData->accel[ACCEL_Z_AXIS] = accel[ACCEL_Z_AXIS];
    readData->gyro[ACCEL_X_AXIS] = gyro[ACCEL_X_AXIS];
    readData->gyro[ACCEL_Y_AXIS] = gyro[ACCEL_Y_AXIS];
    readData->gyro[ACCEL_Z_AXIS] = gyro[ACCEL_Z_AXIS];
}

float MPU6050_Get_Resultant_G(const Smart_City_MPU6050_Data *data)
{
    float x = (float)data->accel[0];
    float y = (float)data->accel[1];
    float z = (float)data->accel[2];
    float raw_vector = sqrtf(x * x + y * y + z * z);
    return raw_vector / ACCEL_SENSITIVITY_16G;
}

float MPU6050_Get_Resultant_Gyro(const Smart_City_MPU6050_Data *data)
{
    float x = (float)data->gyro[0];
    float y = (float)data->gyro[1];
    float z = (float)data->gyro[2];
    float raw_vector = sqrtf(x * x + y * y + z * z);
    return raw_vector / GYRO_SENSITIVITY_250DPS;
}

float MPU6050_Get_Temperature(const Smart_City_MPU6050_Data *data)
{
    return (float)data->temperature;
}
