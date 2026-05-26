#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_log.h>
#include <driver/gpio.h>
#include "mpu6050.h"
#include "dht22.h"
#include "led_control.h"

#define TAG "MAIN"

// Sensor instances
static MPU6050 mpu;
static DHT22   dht;
static LED_Control led;

// Semaphores for task synchronization
static SemaphoreHandle_t sem_mpu;
static SemaphoreHandle_t sem_dht;
static SemaphoreHandle_t sem_led;

// Current sound intensity level (received via MQTT)
static uint8_t current_db_level = 0;

/**
 * Task: Read MPU6050 sensor
 * Period: 100ms
 */
static void task_mpu(void *arg) {
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(100));
        
        if (mpu.read(&mpu) == 0) {
            ESP_LOGI(TAG, "MPU: ax=%.2f ay=%.2f az=%.2f gx=%.2f gy=%.2f gz=%.2f T=%.2f",
                     mpu.ax, mpu.ay, mpu.az,
                     mpu.gx, mpu.gy, mpu.gz,
                     mpu.temp);
        } else {
            ESP_LOGE(TAG, "MPU6050 read error");
        }
    }
}

/**
 * Task: Control LEDs based on sound intensity
 * Triggered: When new dB value is received via MQTT
 */
static void task_led(void *arg) {
    while (1) {
        if (xSemaphoreTake(sem_led, pdMS_TO_TICKS(100)) == pdTRUE) {
            led_control_set_level(&led, current_db_level);
            ESP_LOGI(TAG, "LED: dB level = %d dB", current_db_level);
        }
    }
}

/**
 * Task: Read DHT22 sensor
 * Period: 2000ms (DHT22 needs 2s between readings)
 */
static void task_dht(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(1000)); // Wait before first read
    
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        
        if (dht.read(&dht) == 0) {
            ESP_LOGI(TAG, "DHT22: T=%.1f°C H=%.1f%%",
                     dht.temperature, dht.humidity);
        } else {
            ESP_LOGW(TAG, "DHT22: read error, status=%d", dht.status);
        }
    }
}

/**
 * Update sound intensity from MQTT
 * Call this function when a dB value is received from MQTT broker
 * 
 * @param db_value Sound intensity in dB (0-120)
 */
void sound_intensity_update(uint8_t db_value) {
    current_db_level = db_value;
    xSemaphoreGive(sem_led);
}

/**
 * Arduino setup() - Called once on startup
 */
void setup(void) {
    ESP_LOGI(TAG, "=== IoT Sound & Temperature System ===");
    ESP_LOGI(TAG, "Initializing sensors and tasks...");
    
    // Create semaphores
    sem_mpu = xSemaphoreCreateBinary();
    sem_dht = xSemaphoreCreateBinary();
    sem_led = xSemaphoreCreateBinary();
    
    if (!sem_mpu || !sem_dht || !sem_led) {
        ESP_LOGE(TAG, "Failed to create semaphores");
        return;
    }

    // Initialize sensor structures
    mpu6050_create(&mpu);
    dht22_create(&dht);
    
    // Initialize LED control with GPIO pins
    // LED1 (GPIO 25): Low intensity
    // LED2 (GPIO 26): Medium intensity
    // LED3 (GPIO 27): High intensity
    if (led_control_init(&led, GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_27) != 0) {
        ESP_LOGE(TAG, "Failed to initialize LED control");
    } else {
        ESP_LOGI(TAG, "LED control initialized");
    }

    // Initialize sensors
    if (mpu.init(&mpu) != 0) {
        ESP_LOGE(TAG, "Failed to initialize MPU6050");
    } else {
        ESP_LOGI(TAG, "MPU6050 initialized");
    }
    
    if (dht.init(&dht) != 0) {
        ESP_LOGE(TAG, "Failed to initialize DHT22");
    } else {
        ESP_LOGI(TAG, "DHT22 initialized");
    }

    // Create FreeRTOS tasks
    // MPU6050 reading task (5kHz priority, core 1, 4KB stack)
    xTaskCreatePinnedToCore(
        task_mpu,           // Task function
        "task_mpu",         // Task name
        4096,               // Stack size
        NULL,               // Task parameter
        5,                  // Priority
        NULL,               // Task handle
        1                   // Core ID
    );

    // DHT22 reading task (3kHz priority, core 1, 2KB stack)
    xTaskCreatePinnedToCore(
        task_dht,           // Task function
        "task_dht",         // Task name
        2048,               // Stack size
        NULL,               // Task parameter
        3,                  // Priority
        NULL,               // Task handle
        1                   // Core ID
    );

    // LED control task (2kHz priority, core 1, 2KB stack)
    xTaskCreatePinnedToCore(
        task_led,           // Task function
        "task_led",         // Task name
        2048,               // Stack size
        NULL,               // Task parameter
        2,                  // Priority
        NULL,               // Task handle
        1                   // Core ID
    );

    ESP_LOGI(TAG, "All tasks created successfully");
    ESP_LOGI(TAG, "System ready - waiting for MQTT dB values...");
}


void loop(void) {
    vTaskDelay(pdMS_TO_TICKS(1000)); 
}
