#ifndef MQTT_SERVICE_H
#define MQTT_SERVICE_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the MQTT service. Safe to call even if MQTT is disabled in config.
 */
void mqtt_service_start(void);

#ifdef __cplusplus
}
#endif

#endif // MQTT_SERVICE_H
