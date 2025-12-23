#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "esp_log.h"
#include "mqtt_client.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "mqtt_integration.h"
#include "config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

static const char *TAG = "MQTT_INT";
static esp_mqtt_client_handle_t mqtt_client = NULL;
static EventGroupHandle_t mqtt_event_group = NULL;

#define MQTT_CONNECTED_BIT BIT0

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
    esp_mqtt_event_handle_t event = event_data;
    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
            if (mqtt_event_group) xEventGroupSetBits(mqtt_event_group, MQTT_CONNECTED_BIT);
            break;
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "MQTT_EVENT_DISCONNECTED");
            if (mqtt_event_group) xEventGroupClearBits(mqtt_event_group, MQTT_CONNECTED_BIT);
            break;
        case MQTT_EVENT_SUBSCRIBED:
            ESP_LOGI(TAG, "MQTT_EVENT_SUBSCRIBED, msg_id=%d", event->msg_id);
            break;
        case MQTT_EVENT_UNSUBSCRIBED:
            ESP_LOGI(TAG, "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
            break;
        case MQTT_EVENT_PUBLISHED:
            ESP_LOGI(TAG, "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
            break;
        case MQTT_EVENT_DATA:
            ESP_LOGI(TAG, "MQTT_EVENT_DATA: topic=%.*s, data=%.*s", event->topic_len, event->topic, event->data_len, event->data);
            // Could route incoming MQTT data into application here
            break;
        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "MQTT_EVENT_ERROR");
            break;
        default:
            ESP_LOGD(TAG, "Other MQTT event id:%d", event->event_id);
            break;
    }
}

esp_err_t mqtt_integration_init(void) {
    if (mqtt_client != NULL) {
        ESP_LOGW(TAG, "MQTT already initialized");
        return ESP_OK;
    }
    // Create event group for connection signaling
    if (mqtt_event_group == NULL) mqtt_event_group = xEventGroupCreate();

    // Helper to try starting client for a given URI and wait for connection
    auto_try_start:
    ;
    char broker_uri[256] = {0};
    size_t len = sizeof(broker_uri);
    config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_BROKER), &broker_uri, &len);

    // If config provides broker, try it once. Otherwise use default primary/fallback hosts.
    const char *primary = "mqtt://m.gnss.io.vn";
    const char *fallback = "mqtt://m.ntrip.io.vn";

    // Determine sequence
    const char *first = NULL;
    const char *second = NULL;
    if (len > 1 && strlen(broker_uri) > 0) {
        first = broker_uri;
        second = NULL;
    } else {
        first = primary;
        second = fallback;
    }

    esp_err_t try_start(const char *uri) {
        esp_mqtt_client_config_t cfg = { .uri = uri };
        mqtt_client = esp_mqtt_client_init(&cfg);
        if (mqtt_client == NULL) {
            ESP_LOGE(TAG, "Failed to init MQTT client for %s", uri);
            return ESP_FAIL;
        }
        esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
        esp_mqtt_client_start(mqtt_client);

        // Wait up to 10s for connection
        EventBits_t bits = xEventGroupWaitBits(mqtt_event_group, MQTT_CONNECTED_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(10000));
        if (bits & MQTT_CONNECTED_BIT) {
            ESP_LOGI(TAG, "MQTT connected to %s", uri);
            return ESP_OK;
        }

        // Not connected within timeout, stop and destroy client
        ESP_LOGW(TAG, "MQTT did not connect to %s within timeout", uri);
        esp_mqtt_client_stop(mqtt_client);
        esp_mqtt_client_destroy(mqtt_client);
        mqtt_client = NULL;
        return ESP_FAIL;
    }

    // Try first
    if (first != NULL) {
        ESP_LOGI(TAG, "Attempting MQTT broker: %s", first);
        if (try_start(first) == ESP_OK) return ESP_OK;
    }

    // Try fallback if available
    if (second != NULL) {
        ESP_LOGI(TAG, "Attempting fallback MQTT broker: %s", second);
        if (try_start(second) == ESP_OK) return ESP_OK;
    }

    ESP_LOGE(TAG, "Failed to connect to any MQTT broker");
    return ESP_FAIL;
}

esp_err_t mqtt_integration_publish(const char *topic, const char *data, int qos, bool retain) {
    if (mqtt_client == NULL) return ESP_ERR_INVALID_STATE;
    int msg_id = esp_mqtt_client_publish(mqtt_client, topic, data, 0, qos, retain);
    if (msg_id < 0) return ESP_FAIL;
    return ESP_OK;
}

esp_err_t mqtt_integration_subscribe(const char *topic, int qos) {
    if (mqtt_client == NULL) return ESP_ERR_INVALID_STATE;
    int msg_id = esp_mqtt_client_subscribe(mqtt_client, topic, qos);
    if (msg_id < 0) return ESP_FAIL;
    return ESP_OK;
}

void mqtt_integration_deinit(void) {
    if (mqtt_client) {
        esp_mqtt_client_stop(mqtt_client);
        esp_mqtt_client_destroy(mqtt_client);
        mqtt_client = NULL;
        ESP_LOGI(TAG, "MQTT client stopped and destroyed");
    }
}
