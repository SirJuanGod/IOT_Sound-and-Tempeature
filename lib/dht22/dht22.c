#include "dht22.h"
#include <driver/gpio.h>
#include <esp_timer.h>
#include <soc/gpio_reg.h>
#include <esp_rom_sys.h>

#define DHT_PIN     GPIO_NUM_4
#define DHT_TIMEOUT 100

#define PIN_HIGH()  REG_WRITE(GPIO_OUT_W1TS_REG, (1U << DHT_PIN))
#define PIN_LOW()   REG_WRITE(GPIO_OUT_W1TC_REG, (1U << DHT_PIN))
#define PIN_READ()  ((REG_READ(GPIO_IN_REG) >> DHT_PIN) & 0x1)
#define PIN_OUT()   REG_SET_BIT(GPIO_ENABLE_REG, (1U << DHT_PIN))
#define PIN_IN()    REG_CLR_BIT(GPIO_ENABLE_REG, (1U << DHT_PIN))

static int _wait_level(uint8_t level, int timeout_us) {
    int64_t t0 = esp_timer_get_time();
    while ((int)PIN_READ() != level) {
        if ((esp_timer_get_time() - t0) > timeout_us) return -1;
    }
    return (int)(esp_timer_get_time() - t0);
}

static int _init(DHT22 *dev) {
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << DHT_PIN),
        .mode         = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    PIN_HIGH();
    return 0;
}

static int _read(DHT22 *dev) {
    uint8_t data[5] = {0};

    PIN_OUT();
    PIN_LOW();
    esp_rom_delay_us(1100);
    PIN_HIGH();
    PIN_IN();

    if (_wait_level(0, DHT_TIMEOUT) < 0) { dev->status = -1; return -1; }
    if (_wait_level(1, DHT_TIMEOUT) < 0) { dev->status = -1; return -1; }
    if (_wait_level(0, DHT_TIMEOUT) < 0) { dev->status = -1; return -1; }

    for (int i = 0; i < 40; i++) {
        if (_wait_level(1, DHT_TIMEOUT) < 0) { dev->status = -1; return -1; }
        int t = _wait_level(0, DHT_TIMEOUT);
        if (t < 0) { dev->status = -1; return -1; }
        data[i / 8] <<= 1;
        if (t > 40) data[i / 8] |= 1;
    }

    uint8_t csum = data[0] + data[1] + data[2] + data[3];
    if (csum != data[4]) { dev->status = -2; return -2; }

    uint16_t raw_h = ((uint16_t)data[0] << 8) | data[1];
    uint16_t raw_t = ((uint16_t)(data[2] & 0x7F) << 8) | data[3];
    dev->humidity    = raw_h / 10.0f;
    dev->temperature = raw_t / 10.0f;
    if (data[2] & 0x80) dev->temperature = -dev->temperature;
    dev->status = 0;
    return 0;
}

void dht22_create(DHT22 *dev) {
    dev->init = _init;
    dev->read = _read;
}
