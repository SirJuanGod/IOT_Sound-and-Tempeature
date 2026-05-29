#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#include <esp_log.h>
#include <driver/gpio.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include "mpu6050.h"
#include "led_control.h"

#define TAG "MAIN"

// ─── WiFi / MQTT config ──────────────────────────────────────────────────────
#define WIFI_SSID       "Herrera"
#define WIFI_PASSWORD   "sebastian"

#define MQTT_BROKER     "broker.hivemq.com"
#define MQTT_PORT       1883
#define MQTT_USER       ""
#define MQTT_PASSWORD   ""
#define MQTT_CLIENT_ID  "esp32_iot_node"

#define TOPIC_SUB_DB    "usc/iot/g06/read/device/db"
#define TOPIC_PUB_MPU   "usc/iot/g06/read/device/mpu"

#define MQTT_RECONNECT_MS 5000
// ─────────────────────────────────────────────────────────────────────────────

// ─── Queue message types ──────────────────────────────────────────────────────
typedef struct {
    float ax, ay, az;
    float gx, gy, gz;
} mpu_msg_t;

// Queues
static QueueHandle_t queue_mpu;

// Sensor instances
static MPU6050      mpu;
static LED_Control  led;

// MQTT / WiFi
static WiFiClient   wifi_client;
static PubSubClient mqtt_client(wifi_client);

static uint8_t current_db_level = 0;

// ─── Forward declarations ─────────────────────────────────────────────────────
void sound_intensity_update(uint8_t db_value);

// ─── MQTT callback ────────────────────────────────────────────────────────────
static void mqtt_callback(char *topic, byte *payload, unsigned int length) {
    char buf[16] = {0};
    if (length >= sizeof(buf)) length = sizeof(buf) - 1;
    memcpy(buf, payload, length);

    if (strcmp(topic, TOPIC_SUB_DB) == 0) {
        uint8_t db = (uint8_t)atoi(buf);
        ESP_LOGI(TAG, "MQTT ← [%s] %d dB", topic, db);
        sound_intensity_update(db);
    }
}

// ─── WiFi ─────────────────────────────────────────────────────────────────────
static void wifi_connect(void) {
    ESP_LOGI(TAG, "Connecting to WiFi: %s", WIFI_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    int retries = 0;
    while (WiFi.status() != WL_CONNECTED) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (++retries > 40) { esp_restart(); }
    }
    ESP_LOGI(TAG, "WiFi OK — IP: %s", WiFi.localIP().toString().c_str());
}

// ─── task_mqtt ────────────────────────────────────────────────────────────────
static void task_mqtt(void *arg) {
    wifi_connect();

    mqtt_client.setServer(MQTT_BROKER, MQTT_PORT);
    mqtt_client.setCallback(mqtt_callback);
    mqtt_client.setKeepAlive(60);

    while (1) {
        if (WiFi.status() != WL_CONNECTED) {
            ESP_LOGW(TAG, "WiFi lost, reconnecting…");
            wifi_connect();
        }

        if (!mqtt_client.connected()) {
            ESP_LOGI(TAG, "Connecting MQTT %s:%d…", MQTT_BROKER, MQTT_PORT);
            bool ok = (strlen(MQTT_USER) > 0)
                ? mqtt_client.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASSWORD)
                : mqtt_client.connect(MQTT_CLIENT_ID);

            if (ok) {
                mqtt_client.subscribe(TOPIC_SUB_DB);
                ESP_LOGI(TAG, "MQTT connected, subscribed to %s", TOPIC_SUB_DB);
            } else {
                ESP_LOGE(TAG, "MQTT failed (state=%d), retry %d ms",
                         mqtt_client.state(), MQTT_RECONNECT_MS);
                vTaskDelay(pdMS_TO_TICKS(MQTT_RECONNECT_MS));
                continue;
            }
        }

        mqtt_client.loop();

        // ── Publicar MPU6050 si hay dato nuevo en la cola ─────────────────────
        mpu_msg_t mpu_msg;
        if (xQueueReceive(queue_mpu, &mpu_msg, 0) == pdTRUE) {
            char buf[64];
            snprintf(buf, sizeof(buf),
                     "{\"ax\":%.2f,\"ay\":%.2f,\"az\":%.2f"
                     ",\"gx\":%.2f,\"gy\":%.2f,\"gz\":%.2f}",
                     mpu_msg.ax, mpu_msg.ay, mpu_msg.az,
                     mpu_msg.gx, mpu_msg.gy, mpu_msg.gz);
            mqtt_client.publish(TOPIC_PUB_MPU, buf);
            ESP_LOGI(TAG, "MQTT → MPU %s", buf);
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

// ─── Sensor tasks ─────────────────────────────────────────────────────────────

static void task_mpu(void *arg) {
    mpu_msg_t last = {0};
    
    while (1) {
        /* Leer MPU6050 (no bloqueante) */
        if (mpu6050_read(&mpu) == 0) {
            mpu_msg_t msg = {mpu.ax, mpu.ay, mpu.az, mpu.gx, mpu.gy, mpu.gz};

            /* Solo encolar si hay cambio significativo */
            if (fabsf(msg.ax - last.ax) > 0.05f ||
                fabsf(msg.ay - last.ay) > 0.05f ||
                fabsf(msg.az - last.az) > 0.05f) {
                xQueueOverwrite(queue_mpu, &msg);
                last = msg;
            }
        }
        
        /* Pequeña pausa para no saturar I2C */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void task_led(void *arg) {
    // ─── Patrones de parpadeo por zona de dB ───────────────────────────────
    // Cada patrón es una secuencia de tiempos ON/OFF en ms (termina en 0)
    typedef struct {
        uint8_t  db_min;
        uint8_t  db_max;
        const char *name;
        uint32_t pattern[16]; // ON, OFF, ON, OFF ... 0=fin
    } BlinkZone;

    static const BlinkZone zones[] = {
        {   0,  40, "SILENCIO",
            { 50, 1950, 0 }                                          // pulso corto cada 2 s
        },
        {  41,  60, "BAJO",
            { 200, 800, 0 }                                          // parpadeo lento 1 Hz
        },
        {  61,  75, "MEDIO",
            { 150, 350, 0 }                                          // parpadeo medio ~2 Hz
        },
        {  76,  89, "ALTO",
            { 80, 120, 0 }                                           // parpadeo rápido ~5 Hz
        },
        {  90, 100, "MUY ALTO",
            { 25, 25, 0 }                                            // ráfaga ultra-rápida 20 Hz
        },
        { 101, 109, "PELIGROSO",
            { 20, 20, 20, 20, 20, 20, 300, 0 }                      // ráfaga triple + pausa
        },
        { 110, 255, "CRITICO",
            { 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 500, 0 }     // ráfaga x5 + pausa larga
        },
    };
    static const int NUM_ZONES = sizeof(zones) / sizeof(zones[0]);

    while (1) {
        // Encontrar zona actual basada en db_level
        const BlinkZone *zone = NULL;
        for (int i = 0; i < NUM_ZONES; i++) {
            if (current_db_level >= zones[i].db_min && 
                current_db_level <= zones[i].db_max) {
                zone = &zones[i];
                break;
            }
        }

        if (zone) {
            // Ejecutar patrón de parpadeo
            for (int i = 0; zone->pattern[i] != 0; i++) {
                uint8_t state = (i % 2 == 0) ? 1 : 0;  // ON si índice par, OFF si impar
                led_control_set(&led, state);
                vTaskDelay(pdMS_TO_TICKS(zone->pattern[i]));
            }
        }
    }
}

// ─── Public API ───────────────────────────────────────────────────────────────
void sound_intensity_update(uint8_t db_value) {
    current_db_level = db_value;
    ESP_LOGI(TAG, "dB level updated: %d", db_value);
}

// ─── Arduino setup ────────────────────────────────────────────────────────────
void setup(void) {
    // Boot blink
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << GPIO_NUM_2),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    for (int i = 0; i < 3; i++) {
        gpio_set_level(GPIO_NUM_2, 1); vTaskDelay(pdMS_TO_TICKS(200));
        gpio_set_level(GPIO_NUM_2, 0); vTaskDelay(pdMS_TO_TICKS(200));
    }

    ESP_LOGI(TAG, "=== IoT Motion System (MPU6050 only) ===");

    // Crear cola para MPU
    queue_mpu = xQueueCreate(1, sizeof(mpu_msg_t));

    if (!queue_mpu) {
        ESP_LOGE(TAG, "Failed to create queue");
        return;
    }

    // Inicializar sensores
    mpu6050_create(&mpu);

    if (led_control_init(&led, GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_27) != 0)
        ESP_LOGE(TAG, "LED control init failed");
    
    if (mpu6050_init(&mpu) != 0) 
        ESP_LOGE(TAG, "MPU6050 init failed");

    // Crear tareas
    xTaskCreatePinnedToCore(task_mpu,  "task_mpu",  4096, NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(task_led,  "task_led",  2048, NULL, 2, NULL, 1);
    xTaskCreatePinnedToCore(task_mqtt, "task_mqtt", 6144, NULL, 4, NULL, 0);

    ESP_LOGI(TAG, "All tasks running");
}

void loop(void) {
    vTaskDelay(pdMS_TO_TICKS(1000));
}