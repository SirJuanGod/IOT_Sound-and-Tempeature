#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ══════════════════════════════════════════════════════════════════════
 *  Filtro de Kalman
 * ══════════════════════════════════════════════════════════════════════ */
typedef struct {
    float Q;   /**< Covarianza de ruido de proceso       */
    float R;   /**< Covarianza de ruido de medición      */
    float P;   /**< Covarianza del error de estimación   */
    float x;   /**< Estado estimado actual               */
} KalmanFilter;

/* ══════════════════════════════════════════════════════════════════════
 *  Handle del dispositivo MPU-6050
 * ══════════════════════════════════════════════════════════════════════ */
typedef struct {
    /* ── Configuración I2C ── */
    int i2c_num;        /**< Puerto I2C (0 o 1)           */
    uint8_t addr;       /**< Dirección del MPU6050 (0x68) */
    
    /* ── Salidas filtradas (leer directamente) ── */
    float ax, ay, az;   /**< Aceleración    [g]    */
    float gx, gy, gz;   /**< Velocidad ang. [°/s]  */
    float temp;         /**< Temperatura    [°C]   */

    /* ── Estado interno de los filtros ── */
    KalmanFilter kf_ax,   kf_ay,   kf_az;
    KalmanFilter kf_gx,   kf_gy,   kf_gz;
    KalmanFilter kf_temp;

    /* ── Flags de sincronización ── */
    volatile bool raw_ready;   /**< Buffer crudo listo */
    volatile bool busy;         /**< I2C en progreso   */
    
    /* ── Buffer interno ── */
    uint8_t buffer[14];
    uint8_t buffer_idx;
} MPU6050;

/* ══════════════════════════════════════════════════════════════════════
 *  API pública (compatible con tu main.cpp)
 * ══════════════════════════════════════════════════════════════════════ */

/**
 * Crea/inicializa la estructura MPU6050.
 * @param dev  Puntero al dispositivo
 */
void mpu6050_create(MPU6050 *dev);

/**
 * Inicializa el hardware I2C y el MPU6050.
 * @param dev  Puntero al dispositivo
 * @return     0 si éxito, -1 si error
 */
int mpu6050_init(MPU6050 *dev);

/**
 * Lee datos del MPU6050 (no bloqueante).
 * DEBE llamarse repetidamente en el loop principal.
 * 
 * @param dev  Puntero al dispositivo
 * @return     0 si hay datos nuevos, -1 si no
 */
int mpu6050_read(MPU6050 *dev);

#ifdef __cplusplus
}
#endif