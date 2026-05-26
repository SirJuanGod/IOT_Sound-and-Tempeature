#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MPU6050 {
    float ax, ay, az;
    float gx, gy, gz;
    float temp;
    int (*init)(struct MPU6050 *);
    int (*read)(struct MPU6050 *);
} MPU6050;

void mpu6050_create(MPU6050 *dev);

#ifdef __cplusplus
}
#endif

