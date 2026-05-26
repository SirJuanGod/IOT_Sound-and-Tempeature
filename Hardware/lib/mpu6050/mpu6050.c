#include "mpu6050.h"
#include "driver/i2c.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "MPU6050";

/* Registros MPU6050 */
#define MPU6050_ADDR_DEFAULT        0x68
#define REG_PWR_MGMT_1              0x6B
#define REG_ACCEL_XOUT_H            0x3B

/* ══════════════════════════════════════════════════════════════════════
 *  Filtro de Kalman
 * ══════════════════════════════════════════════════════════════════════ */

static inline void kf_init(KalmanFilter *kf, float Q, float R, float x0) {
    kf->Q = Q;
    kf->R = R;
    kf->P = 1.0f;
    kf->x = x0;
}

static inline float kf_update(KalmanFilter *kf, float z) {
    float P_pred = kf->P + kf->Q;
    float K = P_pred / (P_pred + kf->R);
    kf->x += K * (z - kf->x);
    kf->P = (1.0f - K) * P_pred;
    return kf->x;
}

/* ══════════════════════════════════════════════════════════════════════
 *  Conversión raw → físico + Kalman
 * ══════════════════════════════════════════════════════════════════════ */

static void apply_kalman(MPU6050 *dev) {
    /* Reconstruir int16 desde pares big-endian */
    int16_t rax = (int16_t)(((uint16_t)dev->buffer[0]  << 8) | dev->buffer[1]);
    int16_t ray = (int16_t)(((uint16_t)dev->buffer[2]  << 8) | dev->buffer[3]);
    int16_t raz = (int16_t)(((uint16_t)dev->buffer[4]  << 8) | dev->buffer[5]);
    int16_t rt  = (int16_t)(((uint16_t)dev->buffer[6]  << 8) | dev->buffer[7]);
    int16_t rgx = (int16_t)(((uint16_t)dev->buffer[8]  << 8) | dev->buffer[9]);
    int16_t rgy = (int16_t)(((uint16_t)dev->buffer[10] << 8) | dev->buffer[11]);
    int16_t rgz = (int16_t)(((uint16_t)dev->buffer[12] << 8) | dev->buffer[13]);

    /* Escalar a unidades físicas (±2g, ±250°/s) */
    float maz   = rax / 16384.0f;
    float may   = ray / 16384.0f;
    float max   = raz / 16384.0f;
    float mtemp = rt  / 340.0f  + 36.53f;
    float mgx   = rgx / 131.0f;
    float mgy   = rgy / 131.0f;
    float mgz   = rgz / 131.0f;

    /* Aplicar filtro de Kalman por eje */
    dev->ax   = kf_update(&dev->kf_ax,   maz);
    dev->ay   = kf_update(&dev->kf_ay,   may);
    dev->az   = kf_update(&dev->kf_az,   max);
    dev->temp = kf_update(&dev->kf_temp, mtemp);
    dev->gx   = kf_update(&dev->kf_gx,   mgx);
    dev->gy   = kf_update(&dev->kf_gy,   mgy);
    dev->gz   = kf_update(&dev->kf_gz,   mgz);
}

/* ══════════════════════════════════════════════════════════════════════
 *  I2C - Lectura no bloqueante
 * ══════════════════════════════════════════════════════════════════════ */

static bool i2c_read_mpu(MPU6050 *dev) {
    /* Configurar I2C para lectura burst */
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    
    /* Step 1: START + escribir registro a leer */
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (dev->addr << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write_byte(cmd, REG_ACCEL_XOUT_H, true);
    
    /* Step 2: Repeated START + leer 14 bytes */
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (dev->addr << 1) | I2C_MASTER_READ, true);
    
    for (int i = 0; i < 14; i++) {
        i2c_master_read_byte(cmd, &dev->buffer[i], 
                             (i < 13) ? I2C_MASTER_ACK : I2C_MASTER_NACK);
    }
    
    i2c_master_stop(cmd);
    
    /* Ejecutar comando con timeout pequeño (no bloquea la tarea) */
    esp_err_t ret = i2c_master_cmd_begin(dev->i2c_num, cmd, pdMS_TO_TICKS(10));
    i2c_cmd_link_delete(cmd);
    
    if (ret == ESP_OK) {
        dev->raw_ready = true;
        dev->busy = false;
        return true;
    }
    
    dev->busy = false;
    return false;
}

/* ══════════════════════════════════════════════════════════════════════
 *  API pública
 * ══════════════════════════════════════════════════════════════════════ */

void mpu6050_create(MPU6050 *dev) {
    if (!dev) return;
    
    dev->i2c_num = I2C_NUM_0;  /* Será configurado en init */
    dev->addr = MPU6050_ADDR_DEFAULT;
    dev->raw_ready = false;
    dev->busy = false;
    dev->buffer_idx = 0;
    
    /* Inicializar filtros de Kalman */
    kf_init(&dev->kf_ax,   0.001f,  0.10f,  0.0f);
    kf_init(&dev->kf_ay,   0.001f,  0.10f,  0.0f);
    kf_init(&dev->kf_az,   0.001f,  0.10f,  1.0f);
    kf_init(&dev->kf_gx,   0.003f,  0.03f,  0.0f);
    kf_init(&dev->kf_gy,   0.003f,  0.03f,  0.0f);
    kf_init(&dev->kf_gz,   0.003f,  0.03f,  0.0f);
    kf_init(&dev->kf_temp, 0.0001f, 0.50f, 25.0f);
}

int mpu6050_init(MPU6050 *dev) {
    if (!dev) return -1;
    
    /* Configurar I2C (pines fijos para tu proyecto) */
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = GPIO_NUM_21,   /* Ajusta según tu PCB */
        .scl_io_num = GPIO_NUM_22,   /* Ajusta según tu PCB */
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = 400000,
    };
    
    dev->i2c_num = I2C_NUM_0;
    
    esp_err_t ret = i2c_param_config(dev->i2c_num, &conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C config failed");
        return -1;
    }
    
    ret = i2c_driver_install(dev->i2c_num, I2C_MODE_MASTER, 0, 0, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C driver install failed");
        return -1;
    }
    
    vTaskDelay(pdMS_TO_TICKS(100));
    
    /* Despertar MPU6050 */
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (dev->addr << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write_byte(cmd, REG_PWR_MGMT_1, true);
    i2c_master_write_byte(cmd, 0x00, true);
    i2c_master_stop(cmd);
    
    ret = i2c_master_cmd_begin(dev->i2c_num, cmd, pdMS_TO_TICKS(100));
    i2c_cmd_link_delete(cmd);
    
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "MPU6050 wake-up failed");
        return -1;
    }
    
    ESP_LOGI(TAG, "MPU6050 initialized");
    return 0;
}

int mpu6050_read(MPU6050 *dev) {
    if (!dev) return -1;
    
    /* Iniciar nueva lectura si el bus está libre */
    if (!dev->busy) {
        dev->busy = true;
        dev->raw_ready = false;
        
        if (!i2c_read_mpu(dev)) {
            dev->busy = false;
            return -1;
        }
    }
    
    /* Si hay datos crudos, procesarlos */
    if (dev->raw_ready) {
        dev->raw_ready = false;
        apply_kalman(dev);
        return 0;  /* Datos nuevos disponibles */
    }
    
    return -1;  /* Aún no hay datos */
}