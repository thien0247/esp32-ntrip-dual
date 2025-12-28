#ifndef ESP32_XBEE_MQTT_H
#define ESP32_XBEE_MQTT_H

#include <stdbool.h>

void mqtt_init();
void mqtt_publish_info();
void mqtt_publish_status();
void mqtt_publish_gnss_status();

#endif //ESP32_XBEE_MQTT_H

