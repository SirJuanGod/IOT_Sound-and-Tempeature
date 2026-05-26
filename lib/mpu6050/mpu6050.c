#include "mpu6050.h"
#include <avr/io.h>
#include <avr/interrupt.h>

/* ══════════════════════════════════════════════════════════════════════
 *  Configuración de hardware
 * ══════════════════════════════════════════════════════════════════════ */
#ifndef F_CPU
#  define F_CPU  16000000UL          /* ATmega328P @ 16 MHz              */
#endif
#define TWI_FREQ  400000UL           /* Fast-mode I²C                    */

/**
 * Valor del registro TWBR para la frecuencia deseada con prescaler = 1.
 *   TWBR = (F_CPU / SCL_FREQ – 16) / 2
 *   Para 16 MHz / 400 kHz → TWBR = 12
 */
#define TWBR_VAL  ((uint8_t)(((F_CPU / TWI_FREQ) - 16UL) / 2UL))

/* ── Registros MPU-6050 ─────────────────────────────────────────────── */
#define MPU_ADDR        0x68u
#define REG_PWR_MGMT_1  0x6Bu
#define REG_ACCEL_XOUT  0x3Bu
#define MPU_BUF_LEN     14u          /* ACCEL_XH..GYRO_ZL                */

/* ── Códigos de estado TWI (TWSR & 0xF8) ───────────────────────────── */
#define TW_START         0x08u
#define TW_REP_START     0x10u
#define TW_MT_SLA_ACK    0x18u
#define TW_MT_DATA_ACK   0x28u
#define TW_MR_SLA_ACK    0x40u
#define TW_MR_DATA_ACK   0x50u
#define TW_MR_DATA_NACK  0x58u

/* ── Máscaras de control TWCR ───────────────────────────────────────── */
#define TWCR_BASE   ((1<<TWEN)|(1<<TWIE)|(1<<TWINT))   /* siempre activo */
#define TWCR_START  (TWCR_BASE|(1<<TWSTA))
#define TWCR_STOP   ((1<<TWEN)|(1<<TWINT)|(1<<TWSTO))  /* sin TWIE       */
#define TWCR_ACK    (TWCR_BASE|(1<<TWEA))
#define TWCR_NACK   (TWCR_BASE)

/* ══════════════════════════════════════════════════════════════════════
 *  Máquina de estados TWI  (privada)
 * ══════════════════════════════════════════════════════════════════════ */
typedef enum {
    ST_IDLE = 0,

    /* Secuencia de inicialización: escribir 0x00 en PWR_MGMT_1 */
    ST_INIT_START,   /* enviando START                          */
    ST_INIT_SLAW,    /* enviando SLA+W                          */
    ST_INIT_REG,     /* enviando dirección de registro          */
    ST_INIT_DATA,    /* enviando dato (0x00)                    */

    /* Secuencia de lectura burst de 14 bytes */
    ST_READ_START,   /* enviando START                          */
    ST_READ_SLAW,    /* enviando SLA+W (apuntar registro)       */
    ST_READ_REG,     /* enviando REG_ACCEL_XOUT                 */
    ST_READ_RSTART,  /* enviando Repeated START                 */
    ST_READ_SLAR,    /* enviando SLA+R                          */
    ST_READ_DATA,    /* recibiendo bytes                        */

    ST_ERROR         /* fallo TWI – bus liberado, vuelve IDLE   */
} TWI_State;

/* Variables de estado de la ISR – jamás acceder desde main sin atomicidad */
static volatile TWI_State  g_state = ST_IDLE;
static volatile uint8_t    g_buf[MPU_BUF_LEN];  /* buffer crudo          */
static volatile uint8_t    g_idx;                /* índice de recepción   */
static volatile MPU6050   *g_dev;                /* puntero al dispositivo*/

/* ── Primitivas TWI inline ──────────────────────────────────────────── */
static inline void twi_start (void)           { TWCR = TWCR_START; }
static inline void twi_stop  (void)           { TWCR = TWCR_STOP;  }
static inline void twi_write (uint8_t b)      { TWDR = b; TWCR = TWCR_NACK; }
static inline void twi_ack   (void)           { TWCR = TWCR_ACK;   }
static inline void twi_nack  (void)           { TWCR = TWCR_NACK;  }

/* ══════════════════════════════════════════════════════════════════════
 *  Filtro de Kalman
 * ══════════════════════════════════════════════════════════════════════ */

/**
 * Inicializa un filtro de Kalman con parámetros y valor inicial.
 *
 * @param kf   Puntero al filtro
 * @param Q    Ruido de proceso  (Q pequeño → estado varía lento)
 * @param R    Ruido de medición (R grande  → confía más en el modelo)
 * @param x0   Estimación inicial del estado
 */
static void kf_init(KalmanFilter *kf, float Q, float R, float x0) {
    kf->Q = Q;
    kf->R = R;
    kf->P = 1.0f;   /* incertidumbre inicial alta: converge rápido */
    kf->x = x0;
}

/**
 * Paso de predicción + corrección del filtro de Kalman.
 *
 * @param kf  Filtro a actualizar
 * @param z   Nueva medición
 * @return    Estado estimado filtrado
 */
static float kf_update(KalmanFilter *kf, float z) {
    /* ── Predict ─────────────────────────────────────────────────── */
    float P_pred = kf->P + kf->Q;          /* propagar covarianza    */

    /* ── Update ──────────────────────────────────────────────────── */
    float K   = P_pred / (P_pred + kf->R); /* ganancia de Kalman     */
    kf->x    += K * (z - kf->x);           /* corregir estimación    */
    kf->P     = (1.0f - K) * P_pred;       /* actualizar covarianza  */

    return kf->x;
}

/* ══════════════════════════════════════════════════════════════════════
 *  Conversión raw → físico + Kalman  (se llama en el MAIN LOOP, no ISR)
 * ══════════════════════════════════════════════════════════════════════ */

/**
 * Lee el buffer crudo g_buf[14], convierte a unidades físicas y aplica
 * el filtro de Kalman a cada eje.
 *
 * Factores de escala (FS por defecto del MPU-6050 al encender):
 *   Acelerómetro → ±2 g     → 16384 LSB/g
 *   Giroscopio   → ±250 °/s → 131  LSB/(°/s)
 *   Temperatura  → T = raw/340 + 36.53  [°C]
 */
static void apply_kalman(MPU6050 *dev) {
    /* Reconstruir int16 desde pares big-endian */
    int16_t rax = (int16_t)(((uint16_t)g_buf[0]  << 8) | g_buf[1]);
    int16_t ray = (int16_t)(((uint16_t)g_buf[2]  << 8) | g_buf[3]);
    int16_t raz = (int16_t)(((uint16_t)g_buf[4]  << 8) | g_buf[5]);
    int16_t rt  = (int16_t)(((uint16_t)g_buf[6]  << 8) | g_buf[7]);
    int16_t rgx = (int16_t)(((uint16_t)g_buf[8]  << 8) | g_buf[9]);
    int16_t rgy = (int16_t)(((uint16_t)g_buf[10] << 8) | g_buf[11]);
    int16_t rgz = (int16_t)(((uint16_t)g_buf[12] << 8) | g_buf[13]);

    /* Escalar a unidades físicas */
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
 *  API pública
 * ══════════════════════════════════════════════════════════════════════ */

void mpu6050_init(MPU6050 *dev) {
    /*
     * Parámetros de Kalman por grupo:
     *
     * Acelerómetro  Q=0.001  R=0.10
     *   Q pequeño: la aceleración "real" varía lento en reposo.
     *   R moderado: el sensor tiene ruido mecánico apreciable.
     *   Iniciar az≈1 g (sensor horizontal, gravedad en Z).
     *
     * Giroscopio    Q=0.003  R=0.03
     *   Q ligeramente mayor: el drift del giroscopio agrega variación.
     *   R menor: el gyro es más limpio que el accel a corto plazo.
     *
     * Temperatura   Q=0.0001 R=0.50
     *   La temperatura cambia muy despacio → Q mínimo.
     *   R alto: no nos importa seguirla con precisión inmediata.
     */
    kf_init(&dev->kf_ax,   0.001f,  0.10f,  0.0f);
    kf_init(&dev->kf_ay,   0.001f,  0.10f,  0.0f);
    kf_init(&dev->kf_az,   0.001f,  0.10f,  1.0f);  /* 1 g inicial       */
    kf_init(&dev->kf_gx,   0.003f,  0.03f,  0.0f);
    kf_init(&dev->kf_gy,   0.003f,  0.03f,  0.0f);
    kf_init(&dev->kf_gz,   0.003f,  0.03f,  0.0f);
    kf_init(&dev->kf_temp, 0.0001f, 0.50f, 25.0f);

    dev->raw_ready = 0;
    dev->ready     = 0;
    g_dev          = dev;
    g_state        = ST_IDLE;

    /* ── Configurar periférico TWI ───────────────────────────────── */
    TWSR = 0x00;        /* prescaler = 1 (bits TWPS1:TWPS0 = 00)   */
    TWBR = TWBR_VAL;   /* divisor de bit-rate → 400 kHz            */
    TWCR = (1<<TWEN);  /* habilitar TWI (sin interrupción aún)     */

    /* Arrancar secuencia de wake-up vía ISR */
    g_state = ST_INIT_START;
    twi_start();        /* activa TWIE implícitamente vía TWCR_START */
}

void mpu6050_start_read(MPU6050 *dev) {
    if (g_state != ST_IDLE) return;   /* bus ocupado, ignorar        */
    g_dev          = dev;
    g_idx          = 0;
    dev->raw_ready = 0;               /* limpiar antes del burst     */
    g_state        = ST_READ_START;
    twi_start();
}

uint8_t mpu6050_is_idle(void) {
    return (g_state == ST_IDLE);
}

uint8_t mpu6050_process(MPU6050 *dev) {
    if (!dev->raw_ready) return 0;
    dev->raw_ready = 0;        /* consumir el flag antes de procesar */
    apply_kalman(dev);
    dev->ready = 1;
    return 1;
}

/* ══════════════════════════════════════════════════════════════════════
 *  ISR del periférico TWI
 *
 *  Reglas de oro:
 *    • Sin aritmética float
 *    • Sin llamadas a funciones pesadas
 *    • Sin delays de ningún tipo
 *    • Toda decisión basada en TWSR & 0xF8
 * ══════════════════════════════════════════════════════════════════════ */
ISR(TWI_vect) {
    uint8_t status = TWSR & 0xF8;   /* descartar bits de prescaler    */

    switch (g_state) {

    /* ──────────────────────────────────────────────────────────────
     *  WAKE-UP: escribir 0x00 en REG_PWR_MGMT_1
     * ────────────────────────────────────────────────────────────── */
    case ST_INIT_START:
        if (status != TW_START) goto error;
        g_state = ST_INIT_SLAW;
        twi_write((MPU_ADDR << 1) | 0u);      /* SLA+W                 */
        break;

    case ST_INIT_SLAW:
        if (status != TW_MT_SLA_ACK) goto error;
        g_state = ST_INIT_REG;
        twi_write(REG_PWR_MGMT_1);
        break;

    case ST_INIT_REG:
        if (status != TW_MT_DATA_ACK) goto error;
        g_state = ST_INIT_DATA;
        twi_write(0x00u);                      /* limpiar bit SLEEP     */
        break;

    case ST_INIT_DATA:
        if (status != TW_MT_DATA_ACK) goto error;
        g_state = ST_IDLE;
        twi_stop();                            /* init completado       */
        break;

    /* ──────────────────────────────────────────────────────────────
     *  BURST READ de 14 bytes: ACCEL_X/Y/Z + TEMP + GYRO_X/Y/Z
     *
     *  Protocolo:
     *    START → SLA+W → REG_ACCEL_XOUT → RS → SLA+R →
     *    DATA×13(ACK) → DATA×1(NACK) → STOP
     * ────────────────────────────────────────────────────────────── */
    case ST_READ_START:
        if (status != TW_START) goto error;
        g_state = ST_READ_SLAW;
        twi_write((MPU_ADDR << 1) | 0u);      /* SLA+W: apuntar reg    */
        break;

    case ST_READ_SLAW:
        if (status != TW_MT_SLA_ACK) goto error;
        g_state = ST_READ_REG;
        twi_write(REG_ACCEL_XOUT);
        break;

    case ST_READ_REG:
        if (status != TW_MT_DATA_ACK) goto error;
        g_state = ST_READ_RSTART;
        twi_start();                           /* Repeated START        */
        break;

    case ST_READ_RSTART:
        if (status != TW_REP_START) goto error;
        g_state = ST_READ_SLAR;
        twi_write((MPU_ADDR << 1) | 1u);      /* SLA+R: iniciar lectura*/
        break;

    case ST_READ_SLAR:
        if (status != TW_MR_SLA_ACK) goto error;
        g_idx   = 0u;
        g_state = ST_READ_DATA;
        /*
         * El periférico TWI necesita saber ANTES de recibir el byte
         * si debe enviar ACK o NACK al sensor.
         * Si solo hay 1 byte (no es nuestro caso) → NACK directo.
         */
        if (MPU_BUF_LEN > 1u) twi_ack();
        else                   twi_nack();
        break;

    case ST_READ_DATA:
        if (status != TW_MR_DATA_ACK && status != TW_MR_DATA_NACK)
            goto error;

        g_buf[g_idx++] = TWDR;               /* almacenar byte recibido */

        if (g_idx < MPU_BUF_LEN - 1u) {
            /*
             * Quedan ≥2 bytes por leer → continuar con ACK.
             * El sensor seguirá enviando en el siguiente ciclo SCL.
             */
            twi_ack();
        } else if (g_idx == MPU_BUF_LEN - 1u) {
            /*
             * Próximo byte será el último → informar al sensor con NACK
             * para que libere el bus tras enviarlo.
             */
            twi_nack();
        } else {
            /*
             * g_idx == MPU_BUF_LEN: todos los bytes recibidos.
             * Generar STOP y señalizar al main loop.
             * La aritmética float se hace en mpu6050_process(), no aquí.
             */
            twi_stop();
            g_dev->raw_ready = 1u;
            g_state = ST_IDLE;
        }
        break;

    /* ──────────────────────────────────────────────────────────────
     *  Recuperación de error: liberar bus y volver a IDLE.
     *  mpu6050_start_read() reintentará en el siguiente ciclo.
     * ────────────────────────────────────────────────────────────── */
    error:
    default:
        twi_stop();
        g_state = ST_IDLE;
        break;
    }
}