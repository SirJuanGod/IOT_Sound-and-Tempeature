#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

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
    /* ── Salidas filtradas (leer sólo cuando ready == 1) ── */
    float ax, ay, az;   /**< Aceleración    [g]    */
    float gx, gy, gz;   /**< Velocidad ang. [°/s]  */
    float temp;          /**< Temperatura    [°C]   */

    /* ── Estado interno de los filtros (no modificar) ─────────────── */
    KalmanFilter kf_ax,   kf_ay,   kf_az;
    KalmanFilter kf_gx,   kf_gy,   kf_gz;
    KalmanFilter kf_temp;

    /* ── Flags de sincronización ISR ↔ main loop ───────────────────
     *   raw_ready: la ISR llenó el buffer crudo  (escrito en ISR)
     *   ready:     mpu6050_process() tiene datos  (escrito en main) */
    volatile uint8_t raw_ready;
    volatile uint8_t ready;
} MPU6050;

/**
 * Configura el periférico TWI y despierta el sensor.
 * Llama a sei() ANTES de esta función.
 * No bloquea: la secuencia de wake-up corre por ISR.
 */
void    mpu6050_init(MPU6050 *dev);

/**
 * Dispara una lectura de 14 bytes (burst read no bloqueante).
 * Ignorada si el bus TWI está ocupado: verificar mpu6050_is_idle() primero.
 */
void    mpu6050_start_read(MPU6050 *dev);

/**
 * Procesa el buffer crudo con el filtro de Kalman.
 * Llamar desde el loop principal (nunca desde ISR).
 * Retorna 1 si hay un nuevo sample filtrado listo, 0 si no.
 */
uint8_t mpu6050_process(MPU6050 *dev);

/**
 * Retorna 1 cuando el bus TWI está libre (seguro llamar mpu6050_start_read).
 */
uint8_t mpu6050_is_idle(void);

#ifdef __cplusplus
}
#endif