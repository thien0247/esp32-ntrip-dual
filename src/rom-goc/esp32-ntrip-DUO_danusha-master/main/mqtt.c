/*
 * ESP32 NTRIP Duo - MQTT Service Module
 * 
 * Implements MQTT client with dual server failover:
 * - Server 1: m.gnss.io.vn (primary)
 * - Server 2: m.ntrip.io.vn (backup)
 * - Auto failover when server 1 loses connection
 * - Client ID: rover/base + MAC address
 * - Username/Password: mac address
 * - Topic "info": Device info (sent once)
 * - Topic "status": Status info (sent regularly)
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/event_groups.h>
#include <esp_log.h>
#include <esp_wifi.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_mac.h>
#include <esp_partition.h>
#include <esp_heap_caps.h>
#include <esp_chip_info.h>
#include <esp_ota_ops.h>
#include <cJSON.h>
#include <esp_https_ota.h>
#include <mqtt_client.h>
#include "mqtt.h"
#include "config.h"
#include "wifi.h"
#include "uart.h"
#include "stream_stats.h"
#include "tasks.h"

static const char *TAG = "MQTT";


static TaskHandle_t ota_task_handle = NULL;
static TaskHandle_t mqtt_status_task_handle = NULL;
static bool info_sent_this_connection = false;
static int current_server = 1; // 1 = server 1, 2 = server 2
static char mac_str[18]; // MAC address string (XX:XX:XX:XX:XX:XX + null)
static char mac_topic[13]; // MAC address for topic (lowercase, no colons: xxxxxx)
static char client_id[64]; // Client ID buffer
static char username[13]; // Username (MAC address, lowercase, no colons: xxxxxxxxxxxx)
static char password[13]; // Password (MAC address, lowercase, no colons: xxxxxxxxxxxx)
static char device_type_str[16]; // Device type (rover/base)
static char response_topic[128]; // Cached response topic: rtk/{device_type}/{mac}/response
static uint8_t cached_mac_bytes[6]; // Cached MAC bytes to avoid repeated calls
static bool mac_bytes_cached = false; // Flag to check if MAC bytes are cached
static double base_latitude = 0.0;  // Base station latitude (cached)
static double base_longitude = 0.0; // Base station longitude (cached)
static double base_altitude = 0.0;  // Base station altitude (cached)
static bool base_coords_valid = false; // Flag to check if base coordinates are valid

static void get_mac_bytes(uint8_t *mac);

// Get MAC address and format it as XX:XX:XX:XX:XX:XX
static void get_mac_address_string(char *mac_str, size_t len) {
    uint8_t mac[6];
    get_mac_bytes(mac);
    snprintf(mac_str, len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

// Convert MAC to lowercase for username/password (not used anymore, kept for reference)
__attribute__((unused)) static void get_mac_lowercase(char *mac_str, size_t len) {
    uint8_t mac[6];
    esp_err_t err = esp_wifi_get_mac(ESP_IF_WIFI_STA, mac);
    if (err != ESP_OK) {
        // Try AP interface if STA fails
        err = esp_wifi_get_mac(ESP_IF_WIFI_AP, mac);
    }
    if (err == ESP_OK) {
        snprintf(mac_str, len, "%02x:%02x:%02x:%02x:%02x:%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        // Fallback: use base MAC from system
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(mac_str, len, "%02x:%02x:%02x:%02x:%02x:%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
}

// Get MAC without colons and lowercase for topic
static void get_mac_lowercase_no_colons(char *mac_str, size_t len) {
    uint8_t mac[6];
    get_mac_bytes(mac);
    snprintf(mac_str, len, "%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

// Helper function to get MAC bytes (cached to avoid repeated calls)
static void get_mac_bytes(uint8_t *mac) {
    if (!mac_bytes_cached) {
        esp_err_t err = esp_wifi_get_mac(ESP_IF_WIFI_STA, cached_mac_bytes);
        if (err != ESP_OK) {
            err = esp_wifi_get_mac(ESP_IF_WIFI_AP, cached_mac_bytes);
        }
        if (err != ESP_OK) {
            esp_read_mac(cached_mac_bytes, ESP_MAC_WIFI_STA);
        }
        mac_bytes_cached = true;
    }
    memcpy(mac, cached_mac_bytes, 6);
}

// Helper function to update cached response topic
static void update_response_topic(void) {
    if (strlen(device_type_str) > 0 && strlen(mac_topic) > 0) {
        snprintf(response_topic, sizeof(response_topic), "rtk/%s/%s/response", device_type_str, mac_topic);
    }
}

// Helper function to send MQTT response
static void mqtt_send_response(esp_mqtt_client_handle_t client, const char *status, const char *message) {
    if (client == NULL || strlen(device_type_str) == 0 || strlen(mac_topic) == 0) {
        return;
    }
    
    // Update cached topic if needed
    if (strlen(response_topic) == 0 || strstr(response_topic, device_type_str) == NULL) {
        update_response_topic();
    }
    
    cJSON *response = cJSON_CreateObject();
    cJSON_AddStringToObject(response, "status", status);
    if (message != NULL) {
        cJSON_AddStringToObject(response, "message", message);
    }
    
    char *response_str = cJSON_Print(response);
    if (response_str != NULL) {
        esp_mqtt_client_publish(client, response_topic, response_str, 0, 0, 0);
        free(response_str);
    }
    cJSON_Delete(response);
}

// Helper function to send MQTT response with additional fields
static void mqtt_send_response_ext(esp_mqtt_client_handle_t client, const char *status, const char *message, cJSON *extra_data) {
    if (client == NULL || strlen(device_type_str) == 0 || strlen(mac_topic) == 0) {
        if (extra_data) cJSON_Delete(extra_data);
        return;
    }
    
    // Update cached topic if needed
    if (strlen(response_topic) == 0 || strstr(response_topic, device_type_str) == NULL) {
        update_response_topic();
    }
    
    cJSON *response = cJSON_CreateObject();
    cJSON_AddStringToObject(response, "status", status);
    if (message != NULL) {
        cJSON_AddStringToObject(response, "message", message);
    }
    // Add extra fields directly to response root
    if (extra_data != NULL) {
        cJSON *item = extra_data->child;
        while (item != NULL) {
            cJSON *next = item->next;
            cJSON_DetachItemViaPointer(extra_data, item);
            cJSON_AddItemToObject(response, item->string, item);
            item = next;
        }
        cJSON_Delete(extra_data);
    }
    
    char *response_str = cJSON_Print(response);
    if (response_str != NULL) {
        esp_mqtt_client_publish(client, response_topic, response_str, 0, 0, 0);
        free(response_str);
    }
    cJSON_Delete(response);
}



/**
 * @brief Tác vụ thực hiện cập nhật OTA.
 *
 * @param pvParameter URL của file firmware.
 */
static void ota_task(void *pvParameter)
{
    char *url = (char *)pvParameter;
    ESP_LOGI(TAG, "Bắt đầu cập nhật OTA từ URL: %s", url);
    uart_nmea("$PESP,OTA,START,%s", url);
    mqtt_send_response(mqtt_client, "progress", "Bắt đầu cập nhật OTA");

    esp_http_client_config_t http_config = {
        .url = url,
        .timeout_ms = 15000,
        .keep_alive_enable = true,
    };

    esp_https_ota_config_t ota_config = {
        .http_config = &http_config,
    };

    esp_err_t ret = ESP_FAIL;
    const int max_retries = 3;

    for (int retry_count = 0; retry_count < max_retries; retry_count++) {
        ret = esp_https_ota(&ota_config);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "Cập nhật OTA thành công, đang khởi động lại...");
            uart_nmea("$PESP,OTA,SUCCESS");
            mqtt_send_response(mqtt_client, "ok", "Cập nhật OTA thành công, thiết bị sẽ khởi động lại");
            vTaskDelay(pdMS_TO_TICKS(2000));
            esp_restart();
        } else {
            ESP_LOGW(TAG, "Cập nhật OTA thất bại (lần thử %d/%d): %s", retry_count + 1, max_retries, esp_err_to_name(ret));
            if (retry_count < max_retries - 1) {
                ESP_LOGI(TAG, "Thử lại sau 5 giây...");
                vTaskDelay(pdMS_TO_TICKS(5000));
            }
        }
    }

    ESP_LOGE(TAG, "Cập nhật OTA thất bại sau %d lần thử.", max_retries);
    char error_msg[64];
    snprintf(error_msg, sizeof(error_msg), "Cập nhật OTA thất bại: %s", esp_err_to_name(ret));
    uart_nmea("$PESP,OTA,FAIL,%s", esp_err_to_name(ret));
    mqtt_send_response(mqtt_client, "error", error_msg);

    // Dọn dẹp
    free(url);
    ota_task_handle = NULL;
    vTaskDelete(NULL);
}

// MQTT event handler
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
    esp_mqtt_event_handle_t event = event_data;
    esp_mqtt_client_handle_t client = event->client;
    int msg_id;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
        xEventGroupSetBits(mqtt_event_group, MQTT_CONNECTED_BIT);
        xEventGroupClearBits(mqtt_event_group, MQTT_FAIL_BIT);
        info_sent_this_connection = false; // Reset for new connection
        uart_nmea("$PESP,MQTT,CONNECTED,%d", current_server);
        
        // Subscribe to command topic (ensure device_type_str and mac_topic are initialized)
        if (strlen(device_type_str) > 0 && strlen(mac_topic) > 0) {
            char command_topic[128];
            snprintf(command_topic, sizeof(command_topic), "rtk/%s/%s/cmd", device_type_str, mac_topic);
            msg_id = esp_mqtt_client_subscribe(client, command_topic, 1);
            ESP_LOGI(TAG, "Subscribed to command topic: %s, msg_id=%d", command_topic, msg_id);
        } else {
            ESP_LOGW(TAG, "Device type or MAC not initialized, skipping command topic subscription");
        }
        
        // Publish info topic once when connected
        if (!info_sent_this_connection) {
            mqtt_publish_info();
            info_sent_this_connection = true;
        }
        break;
        
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "MQTT_EVENT_DISCONNECTED");
        // Only clear connected bit and log if this is the current active server
        // This prevents logging disconnect events from previous connection attempts
        EventBits_t bits = xEventGroupGetBits(mqtt_event_group);
        if (bits & MQTT_CONNECTED_BIT) {
            // We were connected, so this is a real disconnect
            xEventGroupClearBits(mqtt_event_group, MQTT_CONNECTED_BIT);
            info_sent_this_connection = false; // Reset for reconnection
            uart_nmea("$PESP,MQTT,DISCONNECTED,%d", current_server);
        } else {
            // We weren't connected, so this is likely from a failed connection attempt
            // Don't log it to avoid spam
            ESP_LOGD(TAG, "MQTT_EVENT_DISCONNECTED (not connected, ignoring)");
        }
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
        ESP_LOGI(TAG, "MQTT_EVENT_DATA");
        ESP_LOGI(TAG, "TOPIC=%.*s", event->topic_len, event->topic);
        ESP_LOGI(TAG, "DATA=%.*s", event->data_len, event->data);
        
        // Process command
        char topic_str[128];
        char data_str[256];
        int len = event->topic_len < sizeof(topic_str) - 1 ? event->topic_len : sizeof(topic_str) - 1;
        memcpy(topic_str, event->topic, len);
        topic_str[len] = '\0';
        
        len = event->data_len < sizeof(data_str) - 1 ? event->data_len : sizeof(data_str) - 1;
        memcpy(data_str, event->data, len);
        data_str[len] = '\0';
        
        // Check if this is command topic
        char expected_command_topic[128];
        snprintf(expected_command_topic, sizeof(expected_command_topic), "rtk/%s/%s/cmd", device_type_str, mac_topic);
        
        if (strcmp(topic_str, expected_command_topic) == 0) {
            // Parse JSON command
            cJSON *json = cJSON_Parse(data_str);
            if (json != NULL) {
                cJSON *cmd = cJSON_GetObjectItem(json, "cmd");
                if (cJSON_IsString(cmd)) {
                    const char *command = cmd->valuestring;
                    ESP_LOGI(TAG, "Received command: %s", command);
                    
                    if (strcmp(command, "reset") == 0 || strcmp(command, "restart") == 0 || strcmp(command, "reset_esp32") == 0) {
                        ESP_LOGI(TAG, "Executing ESP32-S3 reset command from MQTT");
                        uart_nmea("$PESP,MQTT,RESET,ESP32");
                        
                        // Send acknowledgment before reset
                        cJSON *response = cJSON_CreateObject();
                        cJSON_AddStringToObject(response, "status", "ok");
                        cJSON_AddStringToObject(response, "message", "ESP32-S3 will reset in 1 second");
                        char *response_str = cJSON_Print(response);
                        if (response_str != NULL) {
                            char response_topic[128];
                            snprintf(response_topic, sizeof(response_topic), "rtk/%s/%s/response", device_type_str, mac_topic);
                            esp_mqtt_client_publish(client, response_topic, response_str, 0, 0, 0);
                            free(response_str);
                        }
                        cJSON_Delete(response);
                        
                        // Delay 1 second then reset
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        esp_restart();
                    } else if (strcmp(command, "reset_um980") == 0 || strcmp(command, "um980_reset") == 0) {
                        ESP_LOGI(TAG, "Executing UM980 reset command from MQTT");
                        uart_nmea("$PESP,MQTT,RESET,UM980");
                        
                        // Send reset command to UM980 via UART
                        // Common UM980 reset commands: "$RESET" or "RESET" or specific command
                        const char *reset_cmd = "$RESET\r\n";
                        uart_write((char*)reset_cmd, strlen(reset_cmd));
                        mqtt_send_response(client, "ok", "UM980 reset command sent");
                    } else if (strcmp(command, "set_base_coords") == 0 || strcmp(command, "base_coords") == 0) {
                        ESP_LOGI(TAG, "Setting base station coordinates from MQTT");
                        
                        cJSON *lat_item = cJSON_GetObjectItem(json, "latitude");
                        cJSON *lon_item = cJSON_GetObjectItem(json, "longitude");
                        cJSON *alt_item = cJSON_GetObjectItem(json, "altitude");
                        
                        if (lat_item && lon_item && cJSON_IsNumber(lat_item) && cJSON_IsNumber(lon_item)) {
                            double lat = cJSON_GetNumberValue(lat_item);
                            double lon = cJSON_GetNumberValue(lon_item);
                            double alt = 0.0;
                            if (alt_item && cJSON_IsNumber(alt_item)) {
                                alt = cJSON_GetNumberValue(alt_item);
                            }
                            
                            // Validate coordinates
                            if (lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0) {
                                // Convert to degrees and minutes format for NMEA
                                int lat_deg = (int)lat;
                                double lat_min = (lat - lat_deg) * 60.0;
                                char lat_dir = (lat >= 0) ? 'N' : 'S';
                                if (lat < 0) {
                                    lat_deg = -lat_deg;
                                    lat_min = -lat_min;
                                }
                                
                                int lon_deg = (int)lon;
                                double lon_min = (lon - lon_deg) * 60.0;
                                char lon_dir = (lon >= 0) ? 'E' : 'W';
                                if (lon < 0) {
                                    lon_deg = -lon_deg;
                                    lon_min = -lon_min;
                                }
                                
                                // Generate GGA message
                                // Format: $GPGGA,time,lat,N/S,lon,E/W,quality,numSV,HDOP,alt,M,sep,M,diffAge,diffStation*checksum
                                char gga_msg[256];
                                // Use current time if available, otherwise use 0
                                snprintf(gga_msg, sizeof(gga_msg), 
                                    "$GPGGA,000000.00,%02d%09.6f,%c,%03d%09.6f,%c,4,12,1.0,%.2f,M,0.0,M,,",
                                    lat_deg, lat_min, lat_dir,
                                    lon_deg, lon_min, lon_dir,
                                    alt);
                                
                                // Calculate checksum (XOR of all characters between $ and end)
                                uint8_t checksum = 0;
                                int gga_len = strlen(gga_msg);
                                for (int i = 1; i < gga_len; i++) {
                                    checksum ^= gga_msg[i];
                                }
                                
                                // Append checksum and newline - use larger buffer to avoid truncation warning
                                char final_gga[300];
                                int final_len = snprintf(final_gga, sizeof(final_gga), "%s*%02X\r\n", gga_msg, checksum);
                                if (final_len < 0 || final_len >= (int)sizeof(final_gga)) {
                                    ESP_LOGE(TAG, "Failed to format final GGA message");
                                    mqtt_send_response(client, "error", "Failed to format final GGA message");
                                    break;
                                }
                                
                                // Send GGA message to UART
                                uart_write(final_gga, strlen(final_gga));
                                uart_nmea("$PESP,MQTT,BASE,COORDS,%.6f,%.6f,%.2f", lat, lon, alt);
                                
                                // Send success response with coordinates
                                cJSON *data = cJSON_CreateObject();
                                cJSON_AddNumberToObject(data, "latitude", lat);
                                cJSON_AddNumberToObject(data, "longitude", lon);
                                cJSON_AddNumberToObject(data, "altitude", alt);
                                mqtt_send_response_ext(client, "ok", "Base station coordinates set", data);
                            } else {
                                mqtt_send_response(client, "error", "Invalid coordinates (lat: -90 to 90, lon: -180 to 180)");
                            }
                        } else {
                            mqtt_send_response(client, "error", "Missing or invalid latitude/longitude parameters");
                        }
                    } else if (strcmp(command, "ota_update") == 0 || strcmp(command, "ota") == 0) {
                        if (ota_task_handle != NULL) {
                            ESP_LOGW(TAG, "Quá trình cập nhật OTA đang diễn ra");
                            mqtt_send_response(client, "error", "Quá trình cập nhật OTA đang diễn ra");
                        } else {
                            cJSON *url_item = cJSON_GetObjectItem(json, "url");
                            if (url_item && cJSON_IsString(url_item)) {
                                const char *url = url_item->valuestring;
                                if (strlen(url) > 0) {
                                    ESP_LOGI(TAG, "Thực thi lệnh cập nhật OTA từ MQTT, URL: %s", url);
                                    mqtt_send_response(client, "ok", "Đã nhận lệnh OTA, bắt đầu cập nhật...");
                                    char *url_copy = strdup(url);
                                    if (url_copy) {
                                        xTaskCreate(ota_task, "ota_task", 8192, url_copy, TASK_PRIORITY_INTERFACE, &ota_task_handle);
                                    } else {
                                        ESP_LOGE(TAG, "Không thể cấp phát bộ nhớ cho URL OTA");
                                        mqtt_send_response(client, "error", "Lỗi cấp phát bộ nhớ cho URL OTA");
                                    }
                                } else {
                                    mqtt_send_response(client, "error", "Thiếu hoặc không hợp lệ tham số 'url'");
                                }
                            } else {
                                mqtt_send_response(client, "error", "Thiếu tham số 'url'");
                            }
                        }
                    } else if (strcmp(command, "ntrip_a_on") == 0 || strcmp(command, "ntrip_a_enable") == 0) {
                        ESP_LOGI(TAG, "Enabling NTRIP server A from MQTT");
                        config_set_bool1(KEY_CONFIG_NTRIP_SERVER_ACTIVE, true);
                        config_commit();
                        uart_nmea("$PESP,MQTT,NTRIP_A,ENABLE");
                        mqtt_send_response(client, "ok", "NTRIP A enabled, restarting device");
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        esp_restart();
                    } else if (strcmp(command, "ntrip_a_off") == 0 || strcmp(command, "ntrip_a_disable") == 0) {
                        ESP_LOGI(TAG, "Disabling NTRIP server A from MQTT");
                        config_set_bool1(KEY_CONFIG_NTRIP_SERVER_ACTIVE, false);
                        config_commit();
                        uart_nmea("$PESP,MQTT,NTRIP_A,DISABLE");
                        mqtt_send_response(client, "ok", "NTRIP A disabled, restarting device");
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        esp_restart();
                    } else if (strcmp(command, "ntrip_b_on") == 0 || strcmp(command, "ntrip_b_enable") == 0) {
                        ESP_LOGI(TAG, "Enabling NTRIP server B from MQTT");
                        config_set_bool1(KEY_CONFIG_NTRIP_SERVER_2_ACTIVE, true);
                        config_commit();
                        uart_nmea("$PESP,MQTT,NTRIP_B,ENABLE");
                        mqtt_send_response(client, "ok", "NTRIP B enabled, restarting device");
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        esp_restart();
                    } else if (strcmp(command, "ntrip_b_off") == 0 || strcmp(command, "ntrip_b_disable") == 0) {
                        ESP_LOGI(TAG, "Disabling NTRIP server B from MQTT");
                        config_set_bool1(KEY_CONFIG_NTRIP_SERVER_2_ACTIVE, false);
                        config_commit();
                        uart_nmea("$PESP,MQTT,NTRIP_B,DISABLE");
                        mqtt_send_response(client, "ok", "NTRIP B disabled, restarting device");
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        esp_restart();
                    } else if (strcmp(command, "ntrip_a_config") == 0 || strcmp(command, "ntrip_a_set") == 0) {
                        ESP_LOGI(TAG, "Configuring NTRIP server A from MQTT");
                        bool config_changed = false;
                        
                        // Parse configuration parameters
                        cJSON *host = cJSON_GetObjectItem(json, "host");
                        cJSON *port = cJSON_GetObjectItem(json, "port");
                        cJSON *mountpoint = cJSON_GetObjectItem(json, "mountpoint");
                        cJSON *username = cJSON_GetObjectItem(json, "username");
                        cJSON *password = cJSON_GetObjectItem(json, "password");
                        cJSON *active = cJSON_GetObjectItem(json, "active");
                        
                        if (host && cJSON_IsString(host)) {
                            config_set_str(KEY_CONFIG_NTRIP_SERVER_HOST, (char*)host->valuestring);
                            config_changed = true;
                        }
                        if (port && cJSON_IsNumber(port)) {
                            config_set_u16(KEY_CONFIG_NTRIP_SERVER_PORT, (uint16_t)port->valueint);
                            config_changed = true;
                        }
                        if (mountpoint && cJSON_IsString(mountpoint)) {
                            config_set_str(KEY_CONFIG_NTRIP_SERVER_MOUNTPOINT, (char*)mountpoint->valuestring);
                            config_changed = true;
                        }
                        if (username && cJSON_IsString(username)) {
                            config_set_str(KEY_CONFIG_NTRIP_SERVER_USERNAME, (char*)username->valuestring);
                            config_changed = true;
                        }
                        if (password && cJSON_IsString(password)) {
                            config_set_str(KEY_CONFIG_NTRIP_SERVER_PASSWORD, (char*)password->valuestring);
                            config_changed = true;
                        }
                        if (active && cJSON_IsBool(active)) {
                            config_set_bool1(KEY_CONFIG_NTRIP_SERVER_ACTIVE, cJSON_IsTrue(active));
                            config_changed = true;
                        }
                        
                        if (config_changed) {
                            config_commit();
                            uart_nmea("$PESP,MQTT,NTRIP_A,CONFIG");
                            mqtt_send_response(client, "ok", "NTRIP A configured, restarting device");
                            vTaskDelay(pdMS_TO_TICKS(1000));
                            esp_restart();
                        } else {
                            mqtt_send_response(client, "error", "No valid NTRIP A configuration parameters provided");
                        }
                    } else if (strcmp(command, "ntrip_b_config") == 0 || strcmp(command, "ntrip_b_set") == 0) {
                        ESP_LOGI(TAG, "Configuring NTRIP server B from MQTT");
                        bool config_changed = false;
                        
                        // Parse configuration parameters
                        cJSON *host = cJSON_GetObjectItem(json, "host");
                        cJSON *port = cJSON_GetObjectItem(json, "port");
                        cJSON *mountpoint = cJSON_GetObjectItem(json, "mountpoint");
                        cJSON *username = cJSON_GetObjectItem(json, "username");
                        cJSON *password = cJSON_GetObjectItem(json, "password");
                        cJSON *active = cJSON_GetObjectItem(json, "active");
                        
                        if (host && cJSON_IsString(host)) {
                            config_set_str(KEY_CONFIG_NTRIP_SERVER_2_HOST, (char*)host->valuestring);
                            config_changed = true;
                        }
                        if (port && cJSON_IsNumber(port)) {
                            config_set_u16(KEY_CONFIG_NTRIP_SERVER_2_PORT, (uint16_t)port->valueint);
                            config_changed = true;
                        }
                        if (mountpoint && cJSON_IsString(mountpoint)) {
                            config_set_str(KEY_CONFIG_NTRIP_SERVER_2_MOUNTPOINT, (char*)mountpoint->valuestring);
                            config_changed = true;
                        }
                        if (username && cJSON_IsString(username)) {
                            config_set_str(KEY_CONFIG_NTRIP_SERVER_2_USERNAME, (char*)username->valuestring);
                            config_changed = true;
                        }
                        if (password && cJSON_IsString(password)) {
                            config_set_str(KEY_CONFIG_NTRIP_SERVER_2_PASSWORD, (char*)password->valuestring);
                            config_changed = true;
                        }
                        if (active && cJSON_IsBool(active)) {
                            config_set_bool1(KEY_CONFIG_NTRIP_SERVER_2_ACTIVE, cJSON_IsTrue(active));
                            config_changed = true;
                        }
                        
                        if (config_changed) {
                            config_commit();
                            uart_nmea("$PESP,MQTT,NTRIP_B,CONFIG");
                            mqtt_send_response(client, "ok", "NTRIP B configured, restarting device");
                            vTaskDelay(pdMS_TO_TICKS(1000));
                            esp_restart();
                        } else {
                            mqtt_send_response(client, "error", "No valid NTRIP B configuration parameters provided");
                        }
                    } else if (strcmp(command, "set_name") == 0 || strcmp(command, "name") == 0) {
                        ESP_LOGI(TAG, "Setting device name from MQTT");
                        
                        cJSON *name_item = cJSON_GetObjectItem(json, "name");
                        if (name_item && cJSON_IsString(name_item)) {
                            const char *new_name = name_item->valuestring;
                            if (strlen(new_name) > 0 && strlen(new_name) < 64) {
                                config_set_str(KEY_CONFIG_MQTT_DEVICE_NAME, (char*)new_name);
                                config_commit();
                                uart_nmea("$PESP,MQTT,NAME,%s", new_name);
                                
                                // Send success response with name
                                cJSON *data = cJSON_CreateObject();
                                cJSON_AddStringToObject(data, "name", new_name);
                                mqtt_send_response_ext(client, "ok", "Device name updated", data);
                            } else {
                                mqtt_send_response(client, "error", "Invalid name length (1-63 characters)");
                            }
                        } else {
                            mqtt_send_response(client, "error", "Missing or invalid 'name' parameter");
                        }
                    }
                }
                cJSON_Delete(json);
            } else {
                ESP_LOGW(TAG, "Failed to parse command JSON");
            }
        }
        break;
        
    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "MQTT_EVENT_ERROR");
        if (event->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
            ESP_LOGE(TAG, "Transport error: %s", esp_err_to_name(event->error_handle->esp_transport_sock_errno));
        } else if (event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            ESP_LOGE(TAG, "Connection refused");
        }
        xEventGroupSetBits(mqtt_event_group, MQTT_FAIL_BIT);
        break;
        
    default:
        ESP_LOGI(TAG, "Other event id:%d", event->event_id);
        break;
    }
}

// Connect to MQTT server
static esp_err_t mqtt_connect(int server_num) {
    if (mqtt_client != NULL) {
        // Clear event bits before destroying to prevent stale events
        xEventGroupClearBits(mqtt_event_group, MQTT_CONNECTED_BIT | MQTT_FAIL_BIT);
        esp_mqtt_client_stop(mqtt_client);
        esp_mqtt_client_destroy(mqtt_client);
        mqtt_client = NULL;
        // Small delay to allow any pending events to be processed
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    char *host;
    uint16_t port;
    
    if (server_num == 1) {
        config_get_str_blob_alloc(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_HOST), (void **)&host);
        port = config_get_u16(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_PORT));
    } else {
        config_get_str_blob_alloc(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_2_HOST), (void **)&host);
        port = config_get_u16(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_2_PORT));
    }

    if (host == NULL || strlen(host) == 0) {
        ESP_LOGE(TAG, "MQTT host not configured");
        if (host) free(host);
        return ESP_FAIL;
    }

    // Ensure device type is initialized (should already be set in mqtt_connection_task)
    if (strlen(device_type_str) == 0) {
        size_t device_type_len = sizeof(device_type_str);
        config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_DEVICE_TYPE), device_type_str, &device_type_len);
        if (device_type_len == 0 || strlen(device_type_str) == 0) {
            strcpy(device_type_str, "base");
        }
    }

    // Build client ID: device_type + MAC (lowercase, without colons for MQTT compatibility)
    char mac_no_colons[13];
    get_mac_lowercase_no_colons(mac_no_colons, sizeof(mac_no_colons));
    snprintf(client_id, sizeof(client_id), "%s%s", device_type_str, mac_no_colons);
    
    // Get MAC for username/password (lowercase, no colons)
    get_mac_lowercase_no_colons(username, sizeof(username));
    strcpy(password, username);
    
    // Update cached response topic
    update_response_topic();

    ESP_LOGI(TAG, "Connecting to MQTT server %d: %s:%d", server_num, host, port);
    ESP_LOGI(TAG, "Client ID: %s", client_id);
    ESP_LOGI(TAG, "Username: %s", username);

    char uri[256];
    snprintf(uri, sizeof(uri), "mqtt://%s:%d", host, port);

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = uri,
        .credentials.client_id = client_id,
        .credentials.username = username,
        .credentials.authentication.password = password,
    };

    mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    if (mqtt_client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize MQTT client");
        free(host);
        return ESP_FAIL;
    }

    esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_err_t err = esp_mqtt_client_start(mqtt_client);
    
    free(host);
    
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start MQTT client: %s", esp_err_to_name(err));
        return err;
    }

    current_server = server_num;
    return ESP_OK;
}

// Check if WiFi STA is connected and has IP
static bool is_wifi_ready() {
    wifi_sta_status_t sta_status;
    wifi_sta_status(&sta_status);
    return sta_status.connected && sta_status.ip4_addr.addr != 0;
}

// MQTT connection task with failover
static void mqtt_connection_task(void *pvParameters) {
    mqtt_event_group = xEventGroupCreate();
    
    // Cache MAC bytes first (used by all MAC functions)
    get_mac_bytes(cached_mac_bytes);
    mac_bytes_cached = true;
    
    // Get MAC address (with colons for display)
    get_mac_address_string(mac_str, sizeof(mac_str));
    ESP_LOGI(TAG, "Device MAC: %s", mac_str);
    
    // Get MAC address for topic (lowercase, no colons)
    get_mac_lowercase_no_colons(mac_topic, sizeof(mac_topic));
    ESP_LOGI(TAG, "Device MAC (topic): %s", mac_topic);
    
    // Initialize device_type_str from config
    size_t device_type_len = sizeof(device_type_str);
    config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_DEVICE_TYPE), device_type_str, &device_type_len);
    if (device_type_len == 0 || strlen(device_type_str) == 0) {
        strcpy(device_type_str, "base");
    }
    
    // Initialize cached response topic
    update_response_topic();

    while (true) {
        if (!config_get_bool1(CONF_ITEM(KEY_CONFIG_MQTT_ACTIVE))) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        // Wait for WiFi STA connection and IP before connecting MQTT
        if (!is_wifi_ready()) {
            ESP_LOGD(TAG, "Waiting for WiFi connection...");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        // Try server 1 first
        if (mqtt_connect(1) == ESP_OK) {
            // Wait for connection or failure
            EventBits_t bits = xEventGroupWaitBits(mqtt_event_group,
                                                   MQTT_CONNECTED_BIT | MQTT_FAIL_BIT,
                                                   pdFALSE,
                                                   pdFALSE,
                                                   pdMS_TO_TICKS(10000));
            
            if (bits & MQTT_CONNECTED_BIT) {
                ESP_LOGI(TAG, "Connected to server 1");
                // Monitor connection
                while (true) {
                    // Check if WiFi is still connected
                    if (!is_wifi_ready()) {
                        ESP_LOGW(TAG, "WiFi disconnected, stopping MQTT");
                        break;
                    }
                    
                    bits = xEventGroupWaitBits(mqtt_event_group,
                                              MQTT_CONNECTED_BIT,
                                              pdFALSE,
                                              pdFALSE,
                                              pdMS_TO_TICKS(5000));
                    if (!(bits & MQTT_CONNECTED_BIT)) {
                        ESP_LOGW(TAG, "Lost connection to server 1, switching to server 2");
                        break;
                    }
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
            }
        }

        // If server 1 failed or disconnected, try server 2
        ESP_LOGI(TAG, "Connecting to server 2 (backup)");
        if (mqtt_connect(2) == ESP_OK) {
            EventBits_t bits = xEventGroupWaitBits(mqtt_event_group,
                                                   MQTT_CONNECTED_BIT | MQTT_FAIL_BIT,
                                                   pdFALSE,
                                                   pdFALSE,
                                                   pdMS_TO_TICKS(10000));
            
            if (bits & MQTT_CONNECTED_BIT) {
                ESP_LOGI(TAG, "Connected to server 2");
                // Monitor connection and try to reconnect to server 1 periodically
                while (true) {
                    // Check if WiFi is still connected
                    if (!is_wifi_ready()) {
                        ESP_LOGW(TAG, "WiFi disconnected, stopping MQTT");
                        break;
                    }
                    
                    bits = xEventGroupWaitBits(mqtt_event_group,
                                              MQTT_CONNECTED_BIT,
                                              pdFALSE,
                                              pdFALSE,
                                              pdMS_TO_TICKS(30000)); // Check every 30s
                    if (!(bits & MQTT_CONNECTED_BIT)) {
                        ESP_LOGW(TAG, "Lost connection to server 2");
                        break;
                    }
                    // Try to reconnect to server 1 every 60 seconds
                    vTaskDelay(pdMS_TO_TICKS(60000));
                    
                    // Check WiFi before attempting reconnect
                    if (!is_wifi_ready()) {
                        ESP_LOGW(TAG, "WiFi disconnected, cannot reconnect to server 1");
                        continue;
                    }
                    
                    ESP_LOGI(TAG, "Attempting to reconnect to server 1");
                    if (mqtt_connect(1) == ESP_OK) {
                        bits = xEventGroupWaitBits(mqtt_event_group,
                                                  MQTT_CONNECTED_BIT,
                                                  pdFALSE,
                                                  pdFALSE,
                                                  pdMS_TO_TICKS(10000));
                        if (bits & MQTT_CONNECTED_BIT) {
                            ESP_LOGI(TAG, "Reconnected to server 1");
                            break; // Exit server 2 loop, go back to server 1
                        }
                    }
                }
            }
        }

        // Both servers failed, wait before retrying
        ESP_LOGW(TAG, "Both MQTT servers failed, retrying in 30 seconds");
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
}

// Publish device info (sent once)
void mqtt_publish_info() {
    if (mqtt_client == NULL) return;
    
    EventBits_t bits = xEventGroupGetBits(mqtt_event_group);
    if (!(bits & MQTT_CONNECTED_BIT)) {
        ESP_LOGW(TAG, "MQTT not connected, cannot publish info");
        return;
    }

    // Ensure device_type_str and mac_topic are initialized (should already be set)
    if (strlen(device_type_str) == 0) {
        size_t device_type_len = sizeof(device_type_str);
        config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_DEVICE_TYPE), device_type_str, &device_type_len);
        if (device_type_len == 0 || strlen(device_type_str) == 0) {
            strcpy(device_type_str, "base");
        }
        update_response_topic();
    }
    
    if (strlen(mac_topic) == 0) {
        get_mac_lowercase_no_colons(mac_topic, sizeof(mac_topic));
        update_response_topic();
    }
    
    if (strlen(mac_str) == 0) {
        get_mac_address_string(mac_str, sizeof(mac_str));
    }

    // Get device name (use client_id as default if not set)
    char device_name[64];
    size_t name_len = sizeof(device_name);
    config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_DEVICE_NAME), device_name, &name_len);
    if (name_len == 0 || strlen(device_name) == 0) {
        // Use client_id as default name (base/rover + MAC lowercase, no colons)
        char mac_no_colons[13];
        get_mac_lowercase_no_colons(mac_no_colons, sizeof(mac_no_colons));
        snprintf(device_name, sizeof(device_name), "%s%s", device_type_str, mac_no_colons);
    }

    cJSON *root = cJSON_CreateObject();
    
    // Device info
    cJSON_AddStringToObject(root, "device", "ESP32-S3");
    cJSON_AddStringToObject(root, "name", device_name);
    cJSON_AddStringToObject(root, "mac", mac_str);
    cJSON_AddStringToObject(root, "type", device_type_str);
    
    // Firmware info
    cJSON *firmware_info = cJSON_CreateObject();
    const esp_app_desc_t *app_desc = esp_app_get_description();
    
    // Parse firmware version
    int major = 0, minor = 0, patch = 0;
    sscanf(app_desc->version, "%d.%d.%d", &major, &minor, &patch);
    
    cJSON *version_obj = cJSON_CreateObject();
    cJSON_AddNumberToObject(version_obj, "major", major);
    cJSON_AddNumberToObject(version_obj, "minor", minor);
    cJSON_AddNumberToObject(version_obj, "patch", patch);
    cJSON_AddStringToObject(version_obj, "string", app_desc->version);
    cJSON_AddItemToObject(firmware_info, "version", version_obj);
    
    cJSON_AddStringToObject(firmware_info, "idf_version", app_desc->idf_ver);
    cJSON_AddStringToObject(firmware_info, "build_date", app_desc->date);
    cJSON_AddStringToObject(firmware_info, "build_time", app_desc->time);
    cJSON_AddItemToObject(root, "firmware", firmware_info);
    
    // Chip info
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    cJSON_AddNumberToObject(root, "cores", chip_info.cores);
    cJSON_AddNumberToObject(root, "revision", chip_info.revision);
    
    // Chip model
    #ifdef CONFIG_IDF_TARGET_ESP32S3
    cJSON_AddStringToObject(root, "chip_model", "ESP32-S3");
    #elif defined(CONFIG_IDF_TARGET_ESP32)
    cJSON_AddStringToObject(root, "chip_model", "ESP32");
    #elif defined(CONFIG_IDF_TARGET_ESP32C3)
    cJSON_AddStringToObject(root, "chip_model", "ESP32-C3");
    #elif defined(CONFIG_IDF_TARGET_ESP32C6)
    cJSON_AddStringToObject(root, "chip_model", "ESP32-C6");
    #else
    cJSON_AddStringToObject(root, "chip_model", "Unknown");
    #endif
    
    // Chip features
    cJSON *features = cJSON_CreateArray();
    if (chip_info.features & CHIP_FEATURE_EMB_FLASH) {
        cJSON_AddItemToArray(features, cJSON_CreateString("Embedded Flash"));
    }
    if (chip_info.features & CHIP_FEATURE_WIFI_BGN) {
        cJSON_AddItemToArray(features, cJSON_CreateString("WiFi BGN"));
    }
    if (chip_info.features & CHIP_FEATURE_BT) {
        cJSON_AddItemToArray(features, cJSON_CreateString("Bluetooth"));
    }
    if (chip_info.features & CHIP_FEATURE_BLE) {
        cJSON_AddItemToArray(features, cJSON_CreateString("Bluetooth LE"));
    }
    if (chip_info.features & CHIP_FEATURE_IEEE802154) {
        cJSON_AddItemToArray(features, cJSON_CreateString("IEEE 802.15.4"));
    }
    cJSON_AddItemToObject(root, "chip_features", features);
    
    // CPU frequency - get from config or use default
    #ifdef CONFIG_ESP32S3_DEFAULT_CPU_FREQ_MHZ
    uint32_t cpu_freq_mhz = CONFIG_ESP32S3_DEFAULT_CPU_FREQ_MHZ;
    #elif defined(CONFIG_ESP32_DEFAULT_CPU_FREQ_MHZ)
    uint32_t cpu_freq_mhz = CONFIG_ESP32_DEFAULT_CPU_FREQ_MHZ;
    #elif defined(CONFIG_ESP32C3_DEFAULT_CPU_FREQ_MHZ)
    uint32_t cpu_freq_mhz = CONFIG_ESP32C3_DEFAULT_CPU_FREQ_MHZ;
    #elif defined(CONFIG_ESP32C6_DEFAULT_CPU_FREQ_MHZ)
    uint32_t cpu_freq_mhz = CONFIG_ESP32C6_DEFAULT_CPU_FREQ_MHZ;
    #else
    uint32_t cpu_freq_mhz = 240; // Default fallback
    #endif
    cJSON_AddNumberToObject(root, "cpu_freq_mhz", cpu_freq_mhz);
    
    // Flash size - get from partition table
    const esp_partition_t* partition = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    if (partition != NULL) {
        // Estimate flash size from partition offset and size
        // This is approximate, actual flash size may be larger
        uint32_t estimated_flash_size = partition->address + partition->size;
        // Round up to nearest MB
        if (estimated_flash_size > 0) {
            cJSON_AddNumberToObject(root, "flash_size_bytes", estimated_flash_size);
            cJSON_AddNumberToObject(root, "flash_size_mb", (estimated_flash_size + (1024 * 1024) - 1) / (1024 * 1024));
        }
    }
    
    // PSRAM info - check using heap caps
    #ifdef CONFIG_SPIRAM
    size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (psram_total > 0) {
        cJSON_AddNumberToObject(root, "psram_size_bytes", psram_total);
        cJSON_AddNumberToObject(root, "psram_size_mb", psram_total / (1024 * 1024));
        cJSON_AddNumberToObject(root, "psram_free_bytes", psram_free);
        cJSON_AddBoolToObject(root, "psram_available", true);
    } else {
        cJSON_AddBoolToObject(root, "psram_available", false);
    }
    #else
    cJSON_AddBoolToObject(root, "psram_available", false);
    #endif
    
    // Initial heap info
    cJSON *heap = cJSON_CreateObject();
    cJSON_AddNumberToObject(heap, "total_bytes", heap_caps_get_total_size(MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(heap, "free_bytes", heap_caps_get_free_size(MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(heap, "largest_free_block", heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    cJSON_AddItemToObject(root, "heap", heap);
    
    // Reset reason
    esp_reset_reason_t reset_reason = esp_reset_reason();
    const char* reset_reason_str = "UNKNOWN";
    switch (reset_reason) {
        case ESP_RST_POWERON: reset_reason_str = "POWERON"; break;
        case ESP_RST_EXT: reset_reason_str = "EXTERNAL"; break;
        case ESP_RST_SW: reset_reason_str = "SOFTWARE"; break;
        case ESP_RST_PANIC: reset_reason_str = "PANIC"; break;
        case ESP_RST_INT_WDT: reset_reason_str = "INTERRUPT_WATCHDOG"; break;
        case ESP_RST_TASK_WDT: reset_reason_str = "TASK_WATCHDOG"; break;
        case ESP_RST_WDT: reset_reason_str = "OTHER_WATCHDOG"; break;
        case ESP_RST_DEEPSLEEP: reset_reason_str = "DEEPSLEEP"; break;
        case ESP_RST_BROWNOUT: reset_reason_str = "BROWNOUT"; break;
        case ESP_RST_SDIO: reset_reason_str = "SDIO"; break;
        default: break;
    }
    cJSON_AddStringToObject(root, "reset_reason", reset_reason_str);
    
    // MQTT server configuration
    cJSON *mqtt_config = cJSON_CreateObject();
    
    // Server 1 config
    char *host1 = NULL;
    config_get_str_blob_alloc(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_HOST), (void **)&host1);
    uint16_t port1 = config_get_u16(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_PORT));
    cJSON *server1 = cJSON_CreateObject();
    if (host1 != NULL && strlen(host1) > 0) {
        cJSON_AddStringToObject(server1, "host", host1);
        cJSON_AddNumberToObject(server1, "port", port1);
        free(host1);
    } else {
        cJSON_AddStringToObject(server1, "host", "");
        cJSON_AddNumberToObject(server1, "port", 0);
    }
    cJSON_AddItemToObject(mqtt_config, "server1", server1);
    
    // Server 2 config
    char *host2 = NULL;
    config_get_str_blob_alloc(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_2_HOST), (void **)&host2);
    uint16_t port2 = config_get_u16(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_2_PORT));
    cJSON *server2 = cJSON_CreateObject();
    if (host2 != NULL && strlen(host2) > 0) {
        cJSON_AddStringToObject(server2, "host", host2);
        cJSON_AddNumberToObject(server2, "port", port2);
        free(host2);
    } else {
        cJSON_AddStringToObject(server2, "host", "");
        cJSON_AddNumberToObject(server2, "port", 0);
    }
    cJSON_AddItemToObject(mqtt_config, "server2", server2);
    
    cJSON_AddItemToObject(root, "mqtt_config", mqtt_config);
    
    char *json_string = cJSON_Print(root);
    if (json_string != NULL) {
        // Publish to rtk/{device_type}/{mac}/info topic (MAC lowercase, no colons)
        char topic[128];
        snprintf(topic, sizeof(topic), "rtk/%s/%s/info", device_type_str, mac_topic);
        int msg_id = esp_mqtt_client_publish(mqtt_client, topic, json_string, 0, 1, 0);
        ESP_LOGI(TAG, "Published info to %s, msg_id=%d", topic, msg_id);
        free(json_string);
    }
    
    cJSON_Delete(root);
}

// Publish status (sent regularly)
void mqtt_publish_status() {
    if (mqtt_client == NULL) return;
    
    EventBits_t bits = xEventGroupGetBits(mqtt_event_group);
    if (!(bits & MQTT_CONNECTED_BIT)) {
        return; // Silently return if not connected
    }

    // Ensure device_type_str and mac_topic are initialized (should already be set)
    if (strlen(device_type_str) == 0) {
        size_t device_type_len = sizeof(device_type_str);
        config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_DEVICE_TYPE), device_type_str, &device_type_len);
        if (device_type_len == 0 || strlen(device_type_str) == 0) {
            strcpy(device_type_str, "base");
        }
        update_response_topic();
    }
    
    if (strlen(mac_topic) == 0) {
        get_mac_lowercase_no_colons(mac_topic, sizeof(mac_topic));
        update_response_topic();
    }

    cJSON *root = cJSON_CreateObject();
    
    // Uptime
    cJSON_AddNumberToObject(root, "uptime", (int)((double)esp_timer_get_time() / 1000000));
    
    // Heap
    cJSON *heap = cJSON_CreateObject();
    cJSON_AddNumberToObject(heap, "total", heap_caps_get_total_size(MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(heap, "free", heap_caps_get_free_size(MALLOC_CAP_8BIT));
    cJSON_AddItemToObject(root, "heap", heap);
    
    // WiFi status
    wifi_sta_status_t sta_status;
    wifi_sta_status(&sta_status);
    cJSON *wifi = cJSON_CreateObject();
    cJSON_AddBoolToObject(wifi, "connected", sta_status.connected);
    if (sta_status.connected) {
        cJSON_AddStringToObject(wifi, "ssid", sta_status.ssid);
        cJSON_AddNumberToObject(wifi, "rssi", sta_status.rssi);
        char ip_str[16];
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&sta_status.ip4_addr));
        cJSON_AddStringToObject(wifi, "ip", ip_str);
    }
    cJSON_AddItemToObject(root, "wifi", wifi);
    
    // UART stats
    stream_stats_values_t values;
    for (stream_stats_handle_t stats = stream_stats_first(); stats != NULL; stats = stream_stats_next(stats)) {
        stream_stats_values(stats, &values);
        if (strstr(values.name, "uart") != NULL || strcmp(values.name, "uart") == 0) {
            cJSON *uart = cJSON_CreateObject();
            cJSON_AddNumberToObject(uart, "bytes_in", values.total_in);
            cJSON_AddNumberToObject(uart, "bytes_out", values.total_out);
            cJSON_AddNumberToObject(uart, "rate_in", values.rate_in);
            cJSON_AddNumberToObject(uart, "rate_out", values.rate_out);
            cJSON_AddItemToObject(root, "uart", uart);
            break;
        }
    }
    
    // MQTT server status
    EventBits_t mqtt_bits = xEventGroupGetBits(mqtt_event_group);
    cJSON *mqtt = cJSON_CreateObject();
    cJSON_AddBoolToObject(mqtt, "connected", (mqtt_bits & MQTT_CONNECTED_BIT) != 0);
    cJSON_AddNumberToObject(mqtt, "server", current_server);
    
    // Get server host and port info
    if (current_server == 1) {
        char *host = NULL;
        config_get_str_blob_alloc(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_HOST), (void **)&host);
        uint16_t port = config_get_u16(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_PORT));
        if (host != NULL && strlen(host) > 0) {
            cJSON_AddStringToObject(mqtt, "host", host);
            cJSON_AddNumberToObject(mqtt, "port", port);
            free(host);
        }
    } else {
        char *host = NULL;
        config_get_str_blob_alloc(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_2_HOST), (void **)&host);
        uint16_t port = config_get_u16(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_2_PORT));
        if (host != NULL && strlen(host) > 0) {
            cJSON_AddStringToObject(mqtt, "host", host);
            cJSON_AddNumberToObject(mqtt, "port", port);
            free(host);
        }
    }
    
    cJSON_AddItemToObject(root, "mqtt", mqtt);
    
    // Base station coordinates (only for base type)
    if (strcmp(device_type_str, "base") == 0 && base_coords_valid) {
        cJSON *coords = cJSON_CreateObject();
        cJSON_AddNumberToObject(coords, "latitude", base_latitude);
        cJSON_AddNumberToObject(coords, "longitude", base_longitude);
        cJSON_AddNumberToObject(coords, "altitude", base_altitude);
        cJSON_AddItemToObject(root, "coordinates", coords);
    }
    
    char *json_string = cJSON_Print(root);
    if (json_string != NULL) {
        // Publish to rtk/{device_type}/{mac}/status topic (MAC lowercase, no colons)
        char topic[128];
        snprintf(topic, sizeof(topic), "rtk/%s/%s/status", device_type_str, mac_topic);
        int msg_id = esp_mqtt_client_publish(mqtt_client, topic, json_string, 0, 0, 0);
        ESP_LOGD(TAG, "Published status to %s, msg_id=%d", topic, msg_id);
        free(json_string);
    }
    
    cJSON_Delete(root);
}

// Status publishing task
static void mqtt_status_task(void *pvParameters) {
    uint32_t interval = config_get_u32(CONF_ITEM(KEY_CONFIG_MQTT_STATUS_INTERVAL));
    if (interval < 5000) interval = 5000; // Minimum 5 seconds
    
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(interval));
        
        if (config_get_bool1(CONF_ITEM(KEY_CONFIG_MQTT_ACTIVE))) {
            mqtt_publish_status();
        }
    }
}

// Parse GGA message to extract coordinates
// Format: $GPGGA,time,lat,N/S,lon,E/W,quality,numSV,HDOP,alt,M,sep,M,diffAge,diffStation*checksum
// Lat format: DDMM.MMMMMM (e.g., 2101.710000 = 21° 1.71')
// Lon format: DDDMM.MMMMMM (e.g., 10551.252000 = 105° 51.252')
static bool parse_gga_message(const char *gga_msg, double *lat, double *lon, double *alt) {
    if (gga_msg == NULL || (strncmp(gga_msg, "$GPGGA,", 7) != 0 && strncmp(gga_msg, "$GNGGA,", 7) != 0)) {
        return false;
    }
    
    // Parse GGA: $GPGGA,time,lat,N/S,lon,E/W,quality,numSV,HDOP,alt,M,sep,M,diffAge,diffStation*checksum
    char *msg_copy = strdup(gga_msg);
    if (msg_copy == NULL) return false;
    
    // Remove checksum if present
    char *checksum_pos = strchr(msg_copy, '*');
    if (checksum_pos != NULL) {
        *checksum_pos = '\0';
    }
    
    // Remove \r\n if present
    char *newline = strchr(msg_copy, '\r');
    if (newline != NULL) *newline = '\0';
    newline = strchr(msg_copy, '\n');
    if (newline != NULL) *newline = '\0';
    
    // Tokenize by comma
    char *token = strtok(msg_copy, ",");
    int field = 0;
    double parsed_lat = 0.0, parsed_lon = 0.0, parsed_alt = 0.0;
    char lat_dir = 'N', lon_dir = 'E';
    bool has_lat = false, has_lon = false, has_alt = false;
    
    while (token != NULL) {
        switch (field) {
            case 2: // Latitude (DDMM.MMMMMM format, e.g., 2101.710000 = 21° 1.71')
                if (strlen(token) > 0) {
                    double lat_ddmm = atof(token);
                    if (lat_ddmm > 0) {
                        int lat_deg = (int)(lat_ddmm / 100);
                        double lat_min = lat_ddmm - (lat_deg * 100);
                        parsed_lat = lat_deg + lat_min / 60.0;
                        has_lat = true;
                    }
                }
                break;
            case 3: // Latitude direction (N/S)
                if (strlen(token) > 0) {
                    lat_dir = token[0];
                    if (lat_dir == 'S' && has_lat) {
                        parsed_lat = -parsed_lat;
                    }
                }
                break;
            case 4: // Longitude (DDDMM.MMMMMM format, e.g., 10551.252000 = 105° 51.252')
                if (strlen(token) > 0) {
                    double lon_dddmm = atof(token);
                    if (lon_dddmm > 0) {
                        int lon_deg = (int)(lon_dddmm / 100);
                        double lon_min = lon_dddmm - (lon_deg * 100);
                        parsed_lon = lon_deg + lon_min / 60.0;
                        has_lon = true;
                    }
                }
                break;
            case 5: // Longitude direction (E/W)
                if (strlen(token) > 0) {
                    lon_dir = token[0];
                    if (lon_dir == 'W' && has_lon) {
                        parsed_lon = -parsed_lon;
                    }
                }
                break;
            case 9: // Altitude
                if (strlen(token) > 0) {
                    parsed_alt = atof(token);
                    has_alt = true;
                }
                break;
        }
        token = strtok(NULL, ",");
        field++;
    }
    
    free(msg_copy);
    
    if (has_lat && has_lon) {
        *lat = parsed_lat;
        *lon = parsed_lon;
        if (has_alt) {
            *alt = parsed_alt;
        } else {
            *alt = 0.0;
        }
        return true;
    }
    
    return false;
}

// UART handler to parse GGA messages and update base coordinates
static void mqtt_uart_handler(void* handler_args, esp_event_base_t base, int32_t event_id, void* event_data) {
    // Only process if device type is "base"
    if (strlen(device_type_str) == 0 || strcmp(device_type_str, "base") != 0) {
        return;
    }
    
    uint8_t *data = (uint8_t *)event_data;
    int32_t len = event_id;
    
    if (len <= 0 || data == NULL || len >= 4096) {
        return;
    }
    
    // Create null-terminated buffer for string operations
    char *buffer = (char *)malloc(len + 1);
    if (buffer == NULL) {
        return;
    }
    memcpy(buffer, data, len);
    buffer[len] = '\0';
    
    // Process all GGA messages in the buffer
    char *search_start = buffer;
    while (true) {
        // Search for GGA messages ($GPGGA or $GNGGA)
        char *gga_start = strstr(search_start, "$GPGGA");
        if (gga_start == NULL) {
            gga_start = strstr(search_start, "$GNGGA");
        }
        
        if (gga_start == NULL) {
            break; // No more GGA messages
        }
        
        // Find end of line
        char *gga_end = strchr(gga_start, '\r');
        if (gga_end == NULL) {
            gga_end = strchr(gga_start, '\n');
        }
        if (gga_end == NULL) {
            gga_end = gga_start + strlen(gga_start);
        }
        
        // Extract GGA message
        size_t gga_len = gga_end - gga_start;
        if (gga_len > 0 && gga_len < 256) {
            char gga_msg[256];
            memcpy(gga_msg, gga_start, gga_len);
            gga_msg[gga_len] = '\0';
            
            // Parse GGA message
            double lat, lon, alt;
            if (parse_gga_message(gga_msg, &lat, &lon, &alt)) {
                // Validate coordinates
                if (lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0) {
                    // Only update if coordinates changed significantly (avoid frequent updates)
                    bool coords_changed = false;
                    if (!base_coords_valid || 
                        fabs(base_latitude - lat) > 0.000001 || 
                        fabs(base_longitude - lon) > 0.000001 ||
                        fabs(base_altitude - alt) > 0.1) {
                        coords_changed = true;
                    }
                    
                    if (coords_changed) {
                        // Update cached coordinates
                        base_latitude = lat;
                        base_longitude = lon;
                        base_altitude = alt;
                        base_coords_valid = true;
                        
                        // Save to config
                        char lat_str[32], lon_str[32], alt_str[32];
                        snprintf(lat_str, sizeof(lat_str), "%.9f", lat);
                        snprintf(lon_str, sizeof(lon_str), "%.9f", lon);
                        snprintf(alt_str, sizeof(alt_str), "%.2f", alt);
                        config_set_str(KEY_CONFIG_BASE_LATITUDE, lat_str);
                        config_set_str(KEY_CONFIG_BASE_LONGITUDE, lon_str);
                        config_set_str(KEY_CONFIG_BASE_ALTITUDE, alt_str);
                        config_commit();
                        
                        ESP_LOGI(TAG, "Base coordinates updated from GGA: lat=%.9f, lon=%.9f, alt=%.2f", lat, lon, alt);
                        uart_nmea("$PESP,MQTT,BASE,COORDS,AUTO,%.9f,%.9f,%.2f", lat, lon, alt);
                    }
                }
            }
        }
        
        // Move search pointer past this GGA message
        search_start = gga_end + 1;
        if (search_start >= buffer + len) {
            break;
        }
    }
    
    free(buffer);
}

// Initialize MQTT service
void mqtt_init() {
    if (!config_get_bool1(CONF_ITEM(KEY_CONFIG_MQTT_ACTIVE))) {
        ESP_LOGI(TAG, "MQTT service disabled");
        return;
    }

    ESP_LOGI(TAG, "Initializing MQTT service");
    
    // Load base coordinates from config if available
    char lat_str[32], lon_str[32], alt_str[32];
    size_t lat_len = sizeof(lat_str);
    size_t lon_len = sizeof(lon_str);
    size_t alt_len = sizeof(alt_str);
    config_get_str_blob(CONF_ITEM(KEY_CONFIG_BASE_LATITUDE), lat_str, &lat_len);
    config_get_str_blob(CONF_ITEM(KEY_CONFIG_BASE_LONGITUDE), lon_str, &lon_len);
    config_get_str_blob(CONF_ITEM(KEY_CONFIG_BASE_ALTITUDE), alt_str, &alt_len);
    
    if (lat_len > 0 && lon_len > 0 && strlen(lat_str) > 0 && strlen(lon_str) > 0) {
        base_latitude = atof(lat_str);
        base_longitude = atof(lon_str);
        if (alt_len > 0 && strlen(alt_str) > 0) {
            base_altitude = atof(alt_str);
        }
        base_coords_valid = true;
        ESP_LOGI(TAG, "Loaded base coordinates from config: lat=%.9f, lon=%.9f, alt=%.2f", 
                 base_latitude, base_longitude, base_altitude);
    }
    
    // Register UART handler to parse GGA messages for base station
    uart_register_read_handler(mqtt_uart_handler);
    
    // Create connection task
    xTaskCreate(mqtt_connection_task, "mqtt_conn", 8192, NULL, TASK_PRIORITY_INTERFACE, &mqtt_task_handle);
    
    // Create status publishing task
    xTaskCreate(mqtt_status_task, "mqtt_status", 4096, NULL, TASK_PRIORITY_STATS, &mqtt_status_task_handle);
}
