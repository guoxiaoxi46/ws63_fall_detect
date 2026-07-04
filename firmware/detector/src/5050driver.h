/*
 * Copyright (c) 2025 Shenzhen Waveconn Techology Co., Ltd.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *    http://www.apache.org/licenses/LICENSE-2.0
 */
#ifndef SMART_CITY_5050DRIVER_H
#define SMART_CITY_5050DRIVER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum AccelAxisNum {
    ACCEL_X_AXIS = 0,
    ACCEL_Y_AXIS = 1,
    ACCEL_Z_AXIS = 2,
    ACCEL_AXIS_BUTT = 3,
};

typedef struct {
    short temperature;
    short accel[3];
    short gyro[3];
} Smart_City_MPU6050_Data;

#define ACCEL_SENSITIVITY_16G 2048.0f
#define GYRO_SENSITIVITY_250DPS 131.0f

void MPU6050_Init(void);
uint8_t MPU6050ReadID(void);
void MPU6050ReadAcc(short *accData);
void MPU6050ReadGyro(short *gyroData);
void MPU6050ReadTemp(short *tempData);
void MPU6050_ReturnTemp(short *temperature);
void Smart_City_MPU6050_Read_Data(Smart_City_MPU6050_Data *readData);
uint8_t MPU6050_IsReady(void);
float MPU6050_Get_Resultant_G(const Smart_City_MPU6050_Data *data);
float MPU6050_Get_Resultant_Gyro(const Smart_City_MPU6050_Data *data);
float MPU6050_Get_Temperature(const Smart_City_MPU6050_Data *data);

#ifdef __cplusplus
}
#endif

#endif
