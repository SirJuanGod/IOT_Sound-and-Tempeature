#pragma once
#include <stdint.h>
#include <driver/gpio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LED_LEVEL_OFF = 0,
    LED_LEVEL_LOW = 1,
    LED_LEVEL_MEDIUM = 2,
    LED_LEVEL_HIGH = 3
} led_level_t;

typedef struct {
    uint8_t pin_led1;
    uint8_t pin_led2;
    uint8_t pin_led3;
    int (*init)(void);
    void (*set_level)(uint8_t db_level);
} LED_Control;

int led_control_init(LED_Control *dev, uint8_t pin1, uint8_t pin2, uint8_t pin3);
void led_control_set_level(LED_Control *dev, uint8_t db_level);
void led_control_off(LED_Control *dev);

#ifdef __cplusplus
}
#endif

