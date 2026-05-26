#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#include <esp_log.h>
#include <driver/gpio.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include "mpu6050.h"
#include "dht22.h"
#include "led_control.h"

#define TAG "MAIN"

// ─── WiFi / MQTT config ──────────────────────────────────────────────────────
#define WIFI_SSID       "******"
#define WIFI_PASSWORD   "******"

#define MQTT_BROKER     "broker.hivemq.com"
#define MQTT_PORT       1883
#define MQTT_USER       ""
#define MQTT_PASSWORD   ""
#define MQTT_CLIENT_ID  "esp32_iot_node"

#define TOPIC_SUB_DB    "lab_iot_g02/sound/db"
#define TOPIC_PUB_TEMP  "lab_iot_g02/sensor/temp"
#define TOPIC_PUB_HUM   "lab_iot_g02/sensor/humidity"
#define TOPIC_PUB_MPU   "lab_iot_g02/sensor/mpu"

#define MQTT_RECONNECT_MS 5000
// ─────────────────────────────────────────────────────────────────────────────

// ─── Queue message types ──────────────────────────────────────────────────────
typedef struct {
    float temperature;
    float humidity;
} dht_msg_t;

typedef struct {
    float ax, ay, az;
    float gx, gy, gz;
} mpu_msg_t;

// Queues — depth 4: absorbs bursts without blocking the sensor tasks
static QueueHandle_t queue_dht;   // dht_msg_t
static QueueHandle_t queue_mpu;   // mpu_msg_t

// Semaphore for LED task (driven by incoming MQTT dB value)
static SemaphoreHandle_t sem_led;
// ─────────────────────────────────────────────────────────────────────────────

// Sensor instances
static MPU6050      mpu;
static DHT22        dht;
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
// Publica INMEDIATAMENTE cuando hay datos en las colas.
// mqtt_client.loop() se llama en cada iteración para recibir mensajes entrantes.
//
// Priority: 4 | Core: 0 | Stack: 6 KB
static void task_mqtt(void *arg) {
    wifi_connect();

    mqtt_client.setServer(MQTT_BROKER, MQTT_PORT);
    mqtt_client.setCallback(mqtt_callback);
    mqtt_client.setKeepAlive(60);

    while (1) {
        // ── Reconexión WiFi ───────────────────────────────────────────────────
        if (WiFi.status() != WL_CONNECTED) {
            ESP_LOGW(TAG, "WiFi lost, reconnecting…");
            wifi_connect();
        }

        // ── Reconexión MQTT ───────────────────────────────────────────────────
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

        // ── Procesar mensajes entrantes (recepción dB) ────────────────────────
        mqtt_client.loop();

        // ── Publicar DHT22 si hay dato nuevo en la cola ───────────────────────
        dht_msg_t dht_msg;
        if (xQueueReceive(queue_dht, &dht_msg, 0) == pdTRUE) {
            char buf[16];

            snprintf(buf, sizeof(buf), "%.1f", dht_msg.temperature);
            mqtt_client.publish(TOPIC_PUB_TEMP, buf);

            snprintf(buf, sizeof(buf), "%.1f", dht_msg.humidity);
            mqtt_client.publish(TOPIC_PUB_HUM, buf);

            ESP_LOGI(TAG, "MQTT → T=%.1f°C H=%.1f%%",
                     dht_msg.temperature, dht_msg.humidity);
        }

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

        // Cede CPU brevemente; suficiente para no saturar el broker
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

// ─── Sensor tasks ─────────────────────────────────────────────────────────────

// Priority: 5 | Core: 1 | Stack: 4 KB
// Encola cada lectura inmediatamente — task_mqtt la publica sin esperar timer
static void task_mpu(void *arg) {
    mpu_msg_t last = {0};
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (mpu.read(&mpu) == 0) {
            mpu_msg_t msg = {mpu.ax, mpu.ay, mpu.az, mpu.gx, mpu.gy, mpu.gz};

            // Solo encola si hubo cambio mayor a 0.05 g en algún eje
            if (fabsf(msg.ax - last.ax) > 0.05f ||
                fabsf(msg.ay - last.ay) > 0.05f ||
                fabsf(msg.az - last.az) > 0.05f) {
                xQueueOverwrite(queue_mpu, &msg);
                last = msg;
            }
        }
    }
}

// Priority: 3 | Core: 1 | Stack: 2 KB
static void task_dht(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(1000));

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(2000));  // DHT22 necesita mínimo 2 s entre lecturas

        if (dht.read(&dht) == 0) {
            dht_msg_t msg = { dht.temperature, dht.humidity };
            xQueueOverwrite(queue_dht, &msg);

            ESP_LOGI(TAG, "DHT22: T=%.1f°C H=%.1f%%", dht.temperature, dht.humidity);
        } else {
            ESP_LOGW(TAG, "DHT22 error, status=%d", dht.status);
        }
    }
}

// Priority: 2 | Core: 1 | Stack: 2 KB
static void task_led(void *arg) {
    while (1) {
        if (xSemaphoreTake(sem_led, portMAX_DELAY) == pdTRUE) {
            led_control_set_level(&led, current_db_level);
            ESP_LOGI(TAG, "LED: %d dB", current_db_level);
        }
    }
}

// ─── Public API ───────────────────────────────────────────────────────────────
void sound_intensity_update(uint8_t db_value) {
    current_db_level = db_value;
    xSemaphoreGive(sem_led);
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

    ESP_LOGI(TAG, "=== IoT Sound & Temperature System ===");

    // Colas (profundidad 1 con xQueueOverwrite = siempre el dato más reciente)
    queue_dht = xQueueCreate(1, sizeof(dht_msg_t));
    queue_mpu = xQueueCreate(1, sizeof(mpu_msg_t));
    sem_led   = xSemaphoreCreateBinary();

    if (!queue_dht || !queue_mpu || !sem_led) {
        ESP_LOGE(TAG, "Failed to create queues/semaphores");
        return;
    }

    mpu6050_create(&mpu);
    dht22_create(&dht);

    if (led_control_init(&led, GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_27) != 0)
        ESP_LOGE(TAG, "LED control init failed");
    if (mpu.init(&mpu) != 0) ESP_LOGE(TAG, "MPU6050 init failed");
    if (dht.init(&dht) != 0) ESP_LOGE(TAG, "DHT22 init failed");

    //  Tarea         | Prio | Core | Stack
    //  task_mpu      |  5   |  1   | 4 KB   ← sensores en core dedicado
    //  task_dht      |  3   |  1   | 2 KB
    //  task_led      |  2   |  1   | 2 KB
    //  task_mqtt     |  4   |  0   | 6 KB   ← WiFi/MQTT en core 0
    xTaskCreatePinnedToCore(task_mpu,  "task_mpu",  4096, NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(task_dht,  "task_dht",  2048, NULL, 3, NULL, 1);
    xTaskCreatePinnedToCore(task_led,  "task_led",  2048, NULL, 2, NULL, 1);
    xTaskCreatePinnedToCore(task_mqtt, "task_mqtt", 6144, NULL, 4, NULL, 0);

    ESP_LOGI(TAG, "All tasks running");
}

void loop(void) {
    vTaskDelay(pdMS_TO_TICKS(1000));
}