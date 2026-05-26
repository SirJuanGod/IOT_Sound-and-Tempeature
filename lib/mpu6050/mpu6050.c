#include "mpu6050.h"
#include <driver/i2c.h>

#define MPU_ADDR        0x68
#define I2C_PORT        I2C_NUM_0
#define I2C_SDA         21
#define I2C_SCL         22
#define I2C_FREQ        400000
#define REG_PWR_MGMT_1  0x6B
#define REG_ACCEL_XOUT  0x3B

static int _init(MPU6050 *dev) {
    i2c_config_t cfg = {
        .mode             = I2C_MODE_MASTER,
        .sda_io_num       = I2C_SDA,
        .scl_io_num       = I2C_SCL,
        .sda_pullup_en    = GPIO_PULLUP_ENABLE,
        .scl_pullup_en    = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_FREQ,
    };
    i2c_param_config(I2C_PORT, &cfg);
    i2c_driver_install(I2C_PORT, I2C_MODE_MASTER, 0, 0, 0);
    uint8_t wake[2] = {REG_PWR_MGMT_1, 0x00};
    return i2c_master_write_to_device(I2C_PORT, MPU_ADDR, wake, 2, pdMS_TO_TICKS(100));
}

static int _read(MPU6050 *dev) {
    uint8_t reg = REG_ACCEL_XOUT;
    uint8_t buf[14];
    int ret = i2c_master_write_read_device(I2C_PORT, MPU_ADDR, &reg, 1, buf, 14, pdMS_TO_TICKS(100));
    if (ret != 0) return ret;

    int16_t raw_ax = (int16_t)((buf[0]  << 8) | buf[1]);
    int16_t raw_ay = (int16_t)((buf[2]  << 8) | buf[3]);
    int16_t raw_az = (int16_t)((buf[4]  << 8) | buf[5]);
    int16_t raw_t  = (int16_t)((buf[6]  << 8) | buf[7]);
    int16_t raw_gx = (int16_t)((buf[8]  << 8) | buf[9]);
    int16_t raw_gy = (int16_t)((buf[10] << 8) | buf[11]);
    int16_t raw_gz = (int16_t)((buf[12] << 8) | buf[13]);

    dev->ax   = raw_ax / 16384.0f;
    dev->ay   = raw_ay / 16384.0f;
    dev->az   = raw_az / 16384.0f;
    dev->temp = raw_t  / 340.0f + 36.53f;
    dev->gx   = raw_gx / 131.0f;
    dev->gy   = raw_gy / 131.0f;
    dev->gz   = raw_gz / 131.0f;
    return 0;
}

void mpu6050_create(MPU6050 *dev) {
    dev->init = _init;
    dev->read = _read;
}
