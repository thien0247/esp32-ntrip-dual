#pragma once
#include "esp_err.h"

esp_err_t mqtt_integration_init(void);
esp_err_t mqtt_integration_publish(const char *topic, const char *data, int qos, bool retain);
esp_err_t mqtt_integration_subscribe(const char *topic, int qos);
void mqtt_integration_deinit(void);
