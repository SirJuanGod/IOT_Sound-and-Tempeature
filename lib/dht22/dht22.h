#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DHT22 {
    float temperature;
    float humidity;
    int status;
    int (*init)(struct DHT22 *);
    int (*read)(struct DHT22 *);
} DHT22;

void dht22_create(DHT22 *dev);

#ifdef __cplusplus
}
#endif

