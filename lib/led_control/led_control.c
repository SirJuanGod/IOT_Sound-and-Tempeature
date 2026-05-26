#include "led_control.h"
#include <driver/gpio.h>

static LED_Control *led_ctrl = NULL;

static int _init(void) {
    if (led_ctrl == NULL) return -1;
    
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << led_ctrl->pin_led1) | 
                        (1ULL << led_ctrl->pin_led2) | 
                        (1ULL << led_ctrl->pin_led3),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    
    return gpio_config(&io);
}

static void _set_level(uint8_t db_level) {
    if (led_ctrl == NULL) return;
    
    // Turn off all LEDs
    gpio_set_level(led_ctrl->pin_led1, 0);
    gpio_set_level(led_ctrl->pin_led2, 0);
    gpio_set_level(led_ctrl->pin_led3, 0);
    
    // Set LEDs based on intensity levels (dB)
    // Low intensity: < 60 dB - LED1
    // Medium intensity: 60-75 dB - LED1 + LED2
    // High intensity: > 75 dB - LED1 + LED2 + LED3
    
    if (db_level >= 60) {
        gpio_set_level(led_ctrl->pin_led1, 1);
    }
    
    if (db_level >= 68) {
        gpio_set_level(led_ctrl->pin_led2, 1);
    }
    
    if (db_level >= 75) {
        gpio_set_level(led_ctrl->pin_led3, 1);
    }
}

int led_control_init(LED_Control *dev, uint8_t pin1, uint8_t pin2, uint8_t pin3) {
    dev->pin_led1 = pin1;
    dev->pin_led2 = pin2;
    dev->pin_led3 = pin3;
    dev->init = _init;
    dev->set_level = _set_level;
    
    led_ctrl = dev;
    return _init();
}

void led_control_set_level(LED_Control *dev, uint8_t db_level) {
    if (dev == NULL) return;
    led_ctrl = dev;
    _set_level(db_level);
}

void led_control_off(LED_Control *dev) {
    if (dev == NULL) return;
    
    gpio_set_level(dev->pin_led1, 0);
    gpio_set_level(dev->pin_led2, 0);
    gpio_set_level(dev->pin_led3, 0);
}
