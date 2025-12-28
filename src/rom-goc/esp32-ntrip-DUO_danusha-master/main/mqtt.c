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
#include <stdarg.h>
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
#include <mqtt_client.h>
#include <ctype.h>
#include <freertos/task.h>
#include "mqtt.h"
#include "ota.h"
#include "config.h"
#include "wifi.h"
#include "uart.h"
#include "stream_stats.h"
#include "tasks.h"
#include "interface/ntrip.h"

static const char *TAG = "MQTT";

// MQTT event bits
#define MQTT_CONNECTED_BIT BIT0
#define MQTT_FAIL_BIT      BIT1

// Constants
#define MAC_LENGTH                   12
#define MAC_BUFFER_SIZE              13
#define DEVICE_TYPE_MAX_LEN          15
#define CLIENT_ID_MAX_LEN            63
#define TOPIC_MAX_LEN                127
#define URI_MAX_LEN                  255
#define MAX_STRING_FIELD_LEN         255
#define MIN_DEVICE_NAME_LEN          1
#define MAX_DEVICE_NAME_LEN          63
#define MIN_PORT                     1
#define MAX_PORT                     65535
#define RESTART_DELAY_MS             1000
#define MQTT_CLEANUP_DELAY_MS        100
#define MIN_STATUS_INTERVAL_MS       5000
#define DEFAULT_SERVER_NUM           1

// MQTT client and event group
static esp_mqtt_client_handle_t mqtt_client = NULL;
static EventGroupHandle_t mqtt_event_group = NULL;
static TaskHandle_t mqtt_task_handle = NULL;
static int mqtt_task_core = -1;

static TaskHandle_t mqtt_status_task_handle = NULL;
static int mqtt_status_task_core = -1;
static bool info_sent_this_connection = false;
static char client_id[CLIENT_ID_MAX_LEN + 1];
static char device_type_str[DEVICE_TYPE_MAX_LEN + 1];
static char response_topic[TOPIC_MAX_LEN + 1];

/**
 * @brief Convert MAC address to lowercase (safe version)
 * @param mac_lower Output buffer for lowercase MAC
 * @param mac_lower_size Size of output buffer (must be at least MAC_BUFFER_SIZE)
 * @return true if MAC is valid (MAC_LENGTH hex characters), false otherwise
 */
static bool get_mac_lowercase_safe(char *mac_lower, size_t mac_lower_size) {
    if (mac_lower == NULL || mac_lower_size < MAC_BUFFER_SIZE) {
        return false;
    }
    
    const char *mac = config_get_device_mac();
    if (mac == NULL) {
        ESP_LOGW(TAG, "MAC is NULL");
        mac_lower[0] = '\0';
        return false;
    }
    
    size_t mac_len = strlen(mac);
    if (mac_len == 0) {
        ESP_LOGW(TAG, "MAC is empty");
        mac_lower[0] = '\0';
        return false;
    }
    
    if (mac_len != MAC_LENGTH) {
        ESP_LOGW(TAG, "MAC length is %zu, expected %d: %s", mac_len, MAC_LENGTH, mac);
    }
    
    size_t i;
    size_t max_copy = (mac_len < MAC_LENGTH) ? mac_len : MAC_LENGTH;
    max_copy = (max_copy < (mac_lower_size - 1)) ? max_copy : (mac_lower_size - 1);
    
    for (i = 0; i < max_copy; i++) {
        mac_lower[i] = (char)tolower((unsigned char)mac[i]);
    }
    mac_lower[i] = '\0';
    
    ESP_LOGD(TAG, "MAC converted: %s -> %s (len: %zu)", mac, mac_lower, mac_len);
    return (mac_len == MAC_LENGTH);
}

// Helper function to update cached response topic
static void update_response_topic(void) {
    char mac_lower[13];
    if (strlen(device_type_str) > 0 && get_mac_lowercase_safe(mac_lower, sizeof(mac_lower))) {
        snprintf(response_topic, sizeof(response_topic), "rtk/%s/%s/response", device_type_str, mac_lower);
        ESP_LOGD(TAG, "Updated response topic: %s", response_topic);
    }
}

// Helper function to read web version from /www/version.txt
static void get_www_version(char *version_buf, size_t buf_size) {
    if (version_buf == NULL || buf_size == 0) {
        return;
    }
    
    version_buf[0] = '\0'; // Initialize as empty
    
    FILE *f = fopen("/www/version.txt", "r");
    if (f != NULL) {
        // Read first line (trimmed)
        if (fgets(version_buf, buf_size, f) != NULL) {
            // Remove trailing newline and whitespace
            size_t len = strlen(version_buf);
            while (len > 0 && (version_buf[len-1] == '\n' || version_buf[len-1] == '\r' || version_buf[len-1] == ' ' || version_buf[len-1] == '\t')) {
                version_buf[--len] = '\0';
            }
        }
        fclose(f);
    }
    
    // If still empty, set to "unknown"
    if (strlen(version_buf) == 0) {
        snprintf(version_buf, buf_size, "unknown");
    }
}

// Helper function to send MQTT response
static void mqtt_send_response(esp_mqtt_client_handle_t client, const char *status, const char *message) {
    const char *mac = config_get_device_mac();
    if (client == NULL || strlen(device_type_str) == 0 || strlen(mac) == 0) {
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
    const char *mac = config_get_device_mac();
    if (client == NULL || strlen(device_type_str) == 0 || strlen(mac) == 0) {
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



// Helper function to get CPU core info for a task
// Returns: -1 if unknown, 0 for PRO_CPU, 1 for APP_CPU, 2 for both cores
// Note: Sử dụng cached core ID hoặc kiểm tra task state
static int get_task_cpu_core(TaskHandle_t task_handle) {
    if (task_handle == NULL) {
        return -1;
    }
    
    // Kiểm tra task state - nếu task không running, không thể lấy core ID
    eTaskState state = eTaskGetState(task_handle);
    if (state == eDeleted || state == eInvalid) {
        return -1;
    }
    
    // Vì xTaskGetAffinity đã deprecated và xTaskGetCoreID chỉ trả về core hiện tại,
    // ta sẽ dùng cached value hoặc kiểm tra nếu task đang running
    // Nếu task đang running, có thể dùng xTaskGetCoreID() trong chính task đó
    // Nhưng từ bên ngoài, ta chỉ có thể biết được nếu đã lưu khi tạo task
    
    // Với các task được pin bằng xTaskCreatePinnedToCore, ta biết core ID
    // Với các task không pin, ta trả về 2 (có thể chạy trên cả 2 cores)
    
    // Kiểm tra cached values cho MQTT tasks
    if (task_handle == mqtt_task_handle && mqtt_task_core >= 0) {
        return mqtt_task_core;
    }
    if (task_handle == mqtt_status_task_handle && mqtt_status_task_core >= 0) {
        return mqtt_status_task_core;
    }
    
    // Mặc định: nếu không biết, giả sử có thể chạy trên cả 2 cores
    return 2;
}

// Helper function to get current CPU core
static int get_current_cpu_core(void) {
    return xPortGetCoreID();
}

// OTA callbacks để tích hợp với MQTT
static void ota_status_callback(const char *status, const char *message)
{
    if (mqtt_client != NULL) {
        mqtt_send_response(mqtt_client, status, message);
    } else {
        ESP_LOGW(TAG, "OTA status (MQTT not ready): %s - %s", status, message);
    }
}

static void ota_nmea_callback(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    char buffer[256];
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    uart_nmea("%s", buffer);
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
        uart_nmea("$PESP,MQTT,CONNECTED,%d", DEFAULT_SERVER_NUM);
        
        // Subscribe to command topic (ensure device_type_str and mac_topic are initialized)
        const char *mac = config_get_device_mac();
        if (strlen(device_type_str) > 0 && mac != NULL && strlen(mac) > 0) {
            char command_topic[TOPIC_MAX_LEN + 1];
            char mac_lower[MAC_BUFFER_SIZE];
            if (get_mac_lowercase_safe(mac_lower, sizeof(mac_lower))) {
                snprintf(command_topic, sizeof(command_topic), "rtk/%s/%s/cmd", device_type_str, mac_lower);
                msg_id = esp_mqtt_client_subscribe(client, command_topic, 1);
                ESP_LOGI(TAG, "Subscribed to command topic: %s, msg_id=%d", command_topic, msg_id);
            } else {
                ESP_LOGW(TAG, "MAC validation failed, skipping command topic subscription");
            }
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
            uart_nmea("$PESP,MQTT,DISCONNECTED,%d", DEFAULT_SERVER_NUM);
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
        char topic_str[TOPIC_MAX_LEN + 1];
        char data_str[512];  // Increased for larger JSON payloads
        int len = event->topic_len < sizeof(topic_str) - 1 ? event->topic_len : sizeof(topic_str) - 1;
        memcpy(topic_str, event->topic, len);
        topic_str[len] = '\0';
        
        len = event->data_len < sizeof(data_str) - 1 ? event->data_len : sizeof(data_str) - 1;
        memcpy(data_str, event->data, len);
        data_str[len] = '\0';
        
        // Check if this is command topic
        char expected_command_topic[TOPIC_MAX_LEN + 1];
        const char *mac_cmd = config_get_device_mac();
        char mac_lower_cmd[MAC_BUFFER_SIZE];
        if (mac_cmd != NULL && strlen(mac_cmd) > 0 && get_mac_lowercase_safe(mac_lower_cmd, sizeof(mac_lower_cmd))) {
            snprintf(expected_command_topic, sizeof(expected_command_topic), "rtk/%s/%s/cmd", device_type_str, mac_lower_cmd);
        } else {
            ESP_LOGW(TAG, "MAC invalid when processing command, skipping");
            break;
        }
        
        if (strcmp(topic_str, expected_command_topic) == 0) {
            // Parse JSON command
            cJSON *json = cJSON_Parse(data_str);
            if (json != NULL) {
                // Support both "cmd" and "command" fields
                cJSON *cmd = cJSON_GetObjectItem(json, "cmd");
                if (cmd == NULL || !cJSON_IsString(cmd)) {
                    cmd = cJSON_GetObjectItem(json, "command");
                }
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
                            char response_topic_local[TOPIC_MAX_LEN + 1];
                            snprintf(response_topic_local, sizeof(response_topic_local), "rtk/%s/%s/response", device_type_str, mac_lower_cmd);
                            esp_mqtt_client_publish(client, response_topic_local, response_str, 0, 0, 0);
                            free(response_str);
                        }
                        cJSON_Delete(response);
                        
                        // Delay before reset
                        vTaskDelay(pdMS_TO_TICKS(RESTART_DELAY_MS));
                        esp_restart();
                    } else if (strcmp(command, "reset_um980") == 0 || strcmp(command, "um980_reset") == 0) {
                        ESP_LOGI(TAG, "Executing UM980 reset command from MQTT");
                        uart_nmea("$PESP,MQTT,RESET,UM980");
                        
                        // Send reset command to UM980 via UART
                        // Common UM980 reset commands: "$RESET" or "RESET" or specific command
                        const char *reset_cmd = "$RESET\r\n";
                        uart_write((char*)reset_cmd, strlen(reset_cmd));
                        mqtt_send_response(client, "ok", "UM980 reset command sent");
                    } else if (strcmp(command, "ota_update") == 0 || strcmp(command, "ota") == 0) {
                        if (ota_is_running()) {
                            ESP_LOGW(TAG, "Quá trình cập nhật OTA đang diễn ra");
                            mqtt_send_response(client, "error", "Quá trình cập nhật OTA đang diễn ra");
                        } else {
                            cJSON *url_item = cJSON_GetObjectItem(json, "url");
                            if (url_item && cJSON_IsString(url_item)) {
                                const char *url = url_item->valuestring;
                                if (strlen(url) > 0) {
                                    ESP_LOGI(TAG, "Thực thi lệnh cập nhật OTA từ MQTT, URL: %s", url);
                                    if (ota_start(url)) {
                                        mqtt_send_response(client, "ok", "Đã nhận lệnh OTA, bắt đầu cập nhật...");
                                    } else {
                                        mqtt_send_response(client, "error", "Không thể bắt đầu OTA (có thể do lỗi cấp phát bộ nhớ)");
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
                        bool has_error = false;
                        char error_msg[256] = {0};
                        cJSON *updated_fields = cJSON_CreateArray();
                        
                        // Parse configuration parameters
                        cJSON *host = cJSON_GetObjectItem(json, "host");
                        cJSON *port = cJSON_GetObjectItem(json, "port");
                        cJSON *mountpoint = cJSON_GetObjectItem(json, "mountpoint");
                        cJSON *username = cJSON_GetObjectItem(json, "username");
                        cJSON *password = cJSON_GetObjectItem(json, "password");
                        cJSON *active = cJSON_GetObjectItem(json, "active");
                        
                        // Validate and set host
                        if (host) {
                            if (cJSON_IsString(host) && strlen(host->valuestring) > 0) {
                                if (strlen(host->valuestring) <= MAX_STRING_FIELD_LEN) {
                                    ESP_LOGI(TAG, "Setting NTRIP A host: %s", host->valuestring);
                                    config_set_str(KEY_CONFIG_NTRIP_SERVER_HOST, (char*)host->valuestring);
                                    config_changed = true;
                                    cJSON_AddItemToArray(updated_fields, cJSON_CreateString("host"));
                                } else {
                                    snprintf(error_msg, sizeof(error_msg), "Host too long (max 255 chars)");
                                    has_error = true;
                                }
                            } else {
                                snprintf(error_msg, sizeof(error_msg), "Invalid host format (must be non-empty string)");
                                has_error = true;
                            }
                        }
                        
                        // Validate and set port
                        if (port && !has_error) {
                            if (cJSON_IsNumber(port)) {
                                int port_value = port->valueint;
                                if (port_value >= MIN_PORT && port_value <= MAX_PORT) {
                                    ESP_LOGI(TAG, "Setting NTRIP A port: %d", port_value);
                                    config_set_u16(KEY_CONFIG_NTRIP_SERVER_PORT, (uint16_t)port_value);
                                    config_changed = true;
                                    cJSON_AddItemToArray(updated_fields, cJSON_CreateString("port"));
                                } else {
                                    snprintf(error_msg, sizeof(error_msg), "Invalid port (must be 1-65535)");
                                    has_error = true;
                                }
                            } else {
                                snprintf(error_msg, sizeof(error_msg), "Invalid port format (must be number)");
                                has_error = true;
                            }
                        }
                        
                        // Validate and set mountpoint
                        if (mountpoint && !has_error) {
                            if (cJSON_IsString(mountpoint)) {
                                const char *mp = mountpoint->valuestring;
                                if (strlen(mp) > 0 && mp[0] == '/') {
                                    if (strlen(mp) <= MAX_STRING_FIELD_LEN) {
                                        ESP_LOGI(TAG, "Setting NTRIP A mountpoint: %s", mp);
                                        config_set_str(KEY_CONFIG_NTRIP_SERVER_MOUNTPOINT, (char*)mp);
                                        config_changed = true;
                                        cJSON_AddItemToArray(updated_fields, cJSON_CreateString("mountpoint"));
                                    } else {
                                        snprintf(error_msg, sizeof(error_msg), "Mountpoint too long (max 255 chars)");
                                        has_error = true;
                                    }
                                } else {
                                    snprintf(error_msg, sizeof(error_msg), "Invalid mountpoint (must start with '/')");
                                    has_error = true;
                                }
                            } else {
                                snprintf(error_msg, sizeof(error_msg), "Invalid mountpoint format (must be string)");
                                has_error = true;
                            }
                        }
                        
                        // Set username (optional, no strict validation)
                        if (username && !has_error) {
                            if (cJSON_IsString(username)) {
                                if (strlen(username->valuestring) <= MAX_STRING_FIELD_LEN) {
                                    ESP_LOGI(TAG, "Setting NTRIP A username: %s", username->valuestring);
                                    config_set_str(KEY_CONFIG_NTRIP_SERVER_USERNAME, (char*)username->valuestring);
                                    config_changed = true;
                                    cJSON_AddItemToArray(updated_fields, cJSON_CreateString("username"));
                                } else {
                                    snprintf(error_msg, sizeof(error_msg), "Username too long (max 255 chars)");
                                    has_error = true;
                                }
                            } else {
                                snprintf(error_msg, sizeof(error_msg), "Invalid username format (must be string)");
                                has_error = true;
                            }
                        }
                        
                        // Set password (optional, no strict validation)
                        if (password && !has_error) {
                            if (cJSON_IsString(password)) {
                                if (strlen(password->valuestring) <= MAX_STRING_FIELD_LEN) {
                                    ESP_LOGI(TAG, "Setting NTRIP A password: ***");
                                    config_set_str(KEY_CONFIG_NTRIP_SERVER_PASSWORD, (char*)password->valuestring);
                                    config_changed = true;
                                    cJSON_AddItemToArray(updated_fields, cJSON_CreateString("password"));
                                } else {
                                    snprintf(error_msg, sizeof(error_msg), "Password too long (max 255 chars)");
                                    has_error = true;
                                }
                            } else {
                                snprintf(error_msg, sizeof(error_msg), "Invalid password format (must be string)");
                                has_error = true;
                            }
                        }
                        
                        // Set active status
                        if (active && !has_error) {
                            if (cJSON_IsBool(active)) {
                                bool active_value = cJSON_IsTrue(active);
                                ESP_LOGI(TAG, "Setting NTRIP A active: %s", active_value ? "true" : "false");
                                config_set_bool1(KEY_CONFIG_NTRIP_SERVER_ACTIVE, active_value);
                                config_changed = true;
                                cJSON_AddItemToArray(updated_fields, cJSON_CreateString("active"));
                            } else {
                                snprintf(error_msg, sizeof(error_msg), "Invalid active format (must be boolean)");
                                has_error = true;
                            }
                        }
                        
                        if (has_error) {
                            ESP_LOGE(TAG, "NTRIP A configuration error: %s", error_msg);
                            cJSON_Delete(updated_fields);
                            mqtt_send_response(client, "error", error_msg);
                        } else if (config_changed) {
                            ESP_LOGI(TAG, "NTRIP A configuration changed, committing and restarting");
                            config_commit();
                            uart_nmea("$PESP,MQTT,NTRIP_A,CONFIG");
                            
                            // Send detailed response with updated fields
                            cJSON *response_data = cJSON_CreateObject();
                            cJSON_AddStringToObject(response_data, "message", "NTRIP A configured, restarting device");
                            cJSON_AddItemToObject(response_data, "updated_fields", updated_fields);
                            mqtt_send_response_ext(client, "ok", "NTRIP A configured, restarting device", response_data);
                            
                            vTaskDelay(pdMS_TO_TICKS(1000));
                            esp_restart();
                        } else {
                            ESP_LOGW(TAG, "No valid NTRIP A configuration parameters provided");
                            cJSON_Delete(updated_fields);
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
                            if (strlen(new_name) >= MIN_DEVICE_NAME_LEN && strlen(new_name) <= MAX_DEVICE_NAME_LEN) {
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
        vTaskDelay(pdMS_TO_TICKS(MQTT_CLEANUP_DELAY_MS));
    }

    char *host;
    uint16_t port;
    
    // Note: Server switching logic uses server 1 for now
    config_get_str_blob_alloc(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_HOST), (void **)&host);
    port = config_get_u16(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_PORT));
    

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
            strncpy(device_type_str, "base", sizeof(device_type_str) - 1);
            device_type_str[sizeof(device_type_str) - 1] = '\0';
        }
    }

    const char *mac = config_get_device_mac();
    if (mac == NULL || strlen(mac) == 0) {
        ESP_LOGE(TAG, "MAC is NULL or empty, cannot connect to MQTT");
        free(host);
        return ESP_FAIL;
    }
    
    ESP_LOGI(TAG, "Device MAC: %s (length: %d)", mac, strlen(mac));
    
    char mac_lower[13];
    bool mac_valid = get_mac_lowercase_safe(mac_lower, sizeof(mac_lower));
    if (!mac_valid) {
        ESP_LOGW(TAG, "MAC validation warning, but continuing: %s", mac);
    }

    // Build client ID: device_type + MAC (lowercase, without colons for MQTT compatibility)
    snprintf(client_id, sizeof(client_id), "%s%s", device_type_str, mac_lower);
    
    // Get MAC for username/password (lowercase, no colons)
    char username[MAC_BUFFER_SIZE];
    char password[MAC_BUFFER_SIZE];
    strncpy(username, mac_lower, sizeof(username) - 1);
    username[sizeof(username) - 1] = '\0';
    strncpy(password, mac_lower, sizeof(password) - 1);
    password[sizeof(password) - 1] = '\0';
    
    // Update cached response topic
    update_response_topic();

    ESP_LOGI(TAG, "Connecting to MQTT server %d: %s:%d", server_num, host, port);
    ESP_LOGI(TAG, "Client ID: %s", client_id);
    ESP_LOGI(TAG, "Username: %s", username);

    char uri[URI_MAX_LEN + 1];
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

        // Try to connect
        if (mqtt_connect(1) == ESP_OK) {
            // Wait for connection or failure
            EventBits_t bits = xEventGroupWaitBits(mqtt_event_group,
                                                   MQTT_CONNECTED_BIT | MQTT_FAIL_BIT,
                                                   pdFALSE,
                                                   pdFALSE,
                                                   pdMS_TO_TICKS(10000));
            
            if (bits & MQTT_CONNECTED_BIT) {
                ESP_LOGI(TAG, "Connected to MQTT server");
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
                        ESP_LOGW(TAG, "Lost connection to MQTT server");
                        break;
                    }
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
            }
        }

        // Wait before retrying
        ESP_LOGW(TAG, "MQTT connection failed, retrying in 30 seconds");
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

    // Ensure device_type_str is initialized
    if (strlen(device_type_str) == 0) {
        size_t device_type_len = sizeof(device_type_str);
        config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_DEVICE_TYPE), device_type_str, &device_type_len);
        if (device_type_len == 0 || strlen(device_type_str) == 0) {
            strncpy(device_type_str, "base", sizeof(device_type_str) - 1);
            device_type_str[sizeof(device_type_str) - 1] = '\0';
        }
        update_response_topic();
    }
    
    const char *mac = config_get_device_mac();
    if (mac == NULL || strlen(mac) == 0) {
        ESP_LOGE(TAG, "MAC is NULL or empty, cannot publish info");
        return;
    }
    
    char mac_lower[13];
    bool mac_valid = get_mac_lowercase_safe(mac_lower, sizeof(mac_lower));
    if (!mac_valid) {
        ESP_LOGW(TAG, "MAC validation failed, but continuing: %s", mac);
    }
    
    // Create MAC display format (with colons)
    char mac_display[18] = "00:00:00:00:00:00";
    if (strlen(mac) >= 12) {
        snprintf(mac_display, sizeof(mac_display), "%c%c:%c%c:%c%c:%c%c:%c%c:%c%c",
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
            mac[6], mac[7], mac[8], mac[9], mac[10], mac[11]);
    } else {
        ESP_LOGW(TAG, "MAC too short for display format: %s", mac);
    }


    // Get device name (use client_id as default if not set)
    char device_name[64];
    size_t name_len = sizeof(device_name);
    config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_DEVICE_NAME), device_name, &name_len);
    if (name_len == 0 || strlen(device_name) == 0) {
        snprintf(device_name, sizeof(device_name), "%s%s", device_type_str, mac_lower);
    }

    cJSON *root = cJSON_CreateObject();
    
    // Device info
    cJSON_AddStringToObject(root, "device", "ESP32-S3");
    cJSON_AddStringToObject(root, "name", device_name);
    cJSON_AddStringToObject(root, "mac", mac_display);
    cJSON_AddStringToObject(root, "type", device_type_str);
    
    // Firmware info
    const esp_app_desc_t *app_desc = esp_app_get_description();
    
    // Add fw_ver and www_ver to root (short versions for convenience)
    cJSON_AddStringToObject(root, "fw_ver", app_desc->version);
    
    // Get web version from /www/version.txt
    char www_version[32];
    get_www_version(www_version, sizeof(www_version));
    cJSON_AddStringToObject(root, "www_ver", www_version);
    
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
        char topic[TOPIC_MAX_LEN + 1];
        snprintf(topic, sizeof(topic), "rtk/%s/%s/info", device_type_str, mac_lower);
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
            strncpy(device_type_str, "base", sizeof(device_type_str) - 1);
            device_type_str[sizeof(device_type_str) - 1] = '\0';
        }
        update_response_topic();
    }
    
    const char *mac = config_get_device_mac();
    if (mac == NULL || strlen(mac) == 0) {
        ESP_LOGW(TAG, "MAC is NULL or empty, cannot publish status");
        return;
    }
    
    char mac_lower[13];
    bool mac_valid = get_mac_lowercase_safe(mac_lower, sizeof(mac_lower));
    if (!mac_valid) {
        ESP_LOGW(TAG, "MAC validation failed, but continuing: %s", mac);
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
        } else if (strstr(values.name, "ntrip_server") != NULL && strstr(values.name, "ntrip_server_2") == NULL) {
            // NTRIP Server A stats
            cJSON *ntrip_a = cJSON_CreateObject();
            cJSON_AddNumberToObject(ntrip_a, "bytes_in", values.total_in);
            cJSON_AddNumberToObject(ntrip_a, "bytes_out", values.total_out);
            cJSON_AddNumberToObject(ntrip_a, "rate_in", values.rate_in);
            cJSON_AddNumberToObject(ntrip_a, "rate_out", values.rate_out);
            cJSON_AddItemToObject(root, "ntrip_a", ntrip_a);
        } else if (strstr(values.name, "ntrip_server_2") != NULL) {
            // NTRIP Server B stats
            cJSON *ntrip_b = cJSON_CreateObject();
            cJSON_AddNumberToObject(ntrip_b, "bytes_in", values.total_in);
            cJSON_AddNumberToObject(ntrip_b, "bytes_out", values.total_out);
            cJSON_AddNumberToObject(ntrip_b, "rate_in", values.rate_in);
            cJSON_AddNumberToObject(ntrip_b, "rate_out", values.rate_out);
            cJSON_AddItemToObject(root, "ntrip_b", ntrip_b);
        }
    }
    
    // MQTT server status
    EventBits_t mqtt_bits = xEventGroupGetBits(mqtt_event_group);
    cJSON *mqtt = cJSON_CreateObject();
    cJSON_AddBoolToObject(mqtt, "connected", (mqtt_bits & MQTT_CONNECTED_BIT) != 0);
    cJSON_AddNumberToObject(mqtt, "server", DEFAULT_SERVER_NUM);
    
    // Get server host and port info
    char *host = NULL;
    config_get_str_blob_alloc(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_HOST), (void **)&host);
    uint16_t port = config_get_u16(CONF_ITEM(KEY_CONFIG_MQTT_SERVER_1_PORT));
    if (host != NULL && strlen(host) > 0) {
        cJSON_AddStringToObject(mqtt, "host", host);
        cJSON_AddNumberToObject(mqtt, "port", port);
        free(host);
    }
    
    cJSON_AddItemToObject(root, "mqtt", mqtt);
    
    // CPU core information for key tasks
    cJSON *cpu_info = cJSON_CreateObject();
    cJSON_AddNumberToObject(cpu_info, "current_core", get_current_cpu_core());
    
    // MQTT task CPU core
    int mqtt_core = get_task_cpu_core(mqtt_task_handle);
    if (mqtt_core >= 0) {
        cJSON_AddNumberToObject(cpu_info, "mqtt_task_core", mqtt_core);
    }
    
    // MQTT status task CPU core
    int mqtt_status_core = get_task_cpu_core(mqtt_status_task_handle);
    if (mqtt_status_core >= 0) {
        cJSON_AddNumberToObject(cpu_info, "mqtt_status_task_core", mqtt_status_core);
    }
    
    // NTRIP Server A task CPU core (pinned to core 1)
    int ntrip_a_core = ntrip_server_get_cpu_core();
    if (ntrip_a_core >= 0) {
        cJSON_AddNumberToObject(cpu_info, "ntrip_a_task_core", ntrip_a_core);
    }
    
    // NTRIP Server B task CPU core (pinned to core 1)
    int ntrip_b_core = ntrip_server_2_get_cpu_core();
    if (ntrip_b_core >= 0) {
        cJSON_AddNumberToObject(cpu_info, "ntrip_b_task_core", ntrip_b_core);
    }
    
    cJSON_AddItemToObject(root, "cpu", cpu_info);
    
    char *json_string = cJSON_Print(root);
    if (json_string != NULL) {
        // Publish to rtk/{device_type}/{mac}/status topic (MAC lowercase, no colons)
        char topic[TOPIC_MAX_LEN + 1];
        snprintf(topic, sizeof(topic), "rtk/%s/%s/status", device_type_str, mac_lower);
        int msg_id = esp_mqtt_client_publish(mqtt_client, topic, json_string, 0, 0, 0);
        ESP_LOGD(TAG, "Published status to %s, msg_id=%d", topic, msg_id);
        free(json_string);
    }
    
    cJSON_Delete(root);
}

/**
 * @brief Publish GNSS/UART status to MQTT topic
 * 
 * Publishes detailed GNSS/UART connection status to rtk/{device_type}/{mac}/gnss_status topic
 */
void mqtt_publish_gnss_status() {
    if (mqtt_client == NULL) return;
    
    EventBits_t bits = xEventGroupGetBits(mqtt_event_group);
    if (!(bits & MQTT_CONNECTED_BIT)) {
        return; // Silently return if not connected
    }

    // Ensure device_type_str and mac_topic are initialized
    if (strlen(device_type_str) == 0) {
        size_t device_type_len = sizeof(device_type_str);
        config_get_str_blob(CONF_ITEM(KEY_CONFIG_MQTT_DEVICE_TYPE), device_type_str, &device_type_len);
        if (device_type_len == 0 || strlen(device_type_str) == 0) {
            strncpy(device_type_str, "base", sizeof(device_type_str) - 1);
            device_type_str[sizeof(device_type_str) - 1] = '\0';
        }
        update_response_topic();
    }
    
    const char *mac = config_get_device_mac();
    if (mac == NULL || strlen(mac) == 0) {
        ESP_LOGW(TAG, "MAC is NULL or empty, cannot publish GNSS status");
        return;
    }
    
    char mac_lower[MAC_BUFFER_SIZE];
    bool mac_valid = get_mac_lowercase_safe(mac_lower, sizeof(mac_lower));
    if (!mac_valid) {
        ESP_LOGW(TAG, "MAC validation failed, but continuing: %s", mac);
    }

    // Get UART/GNSS status
    uart_gnss_status_t gnss_status;
    bool status_ok = uart_get_gnss_status(&gnss_status);
    
    cJSON *root = cJSON_CreateObject();
    
    if (status_ok) {
        cJSON_AddBoolToObject(root, "initialized", gnss_status.initialized);
        cJSON_AddBoolToObject(root, "connected", gnss_status.connected);
        cJSON_AddNumberToObject(root, "port", gnss_status.port);
        
        if (gnss_status.buffered_data_len >= 0) {
            cJSON_AddNumberToObject(root, "buffered_data_len", gnss_status.buffered_data_len);
        } else {
            cJSON_AddNullToObject(root, "buffered_data_len");
        }
        
        cJSON_AddNumberToObject(root, "total_bytes_in", gnss_status.total_bytes_in);
        cJSON_AddNumberToObject(root, "total_bytes_out", gnss_status.total_bytes_out);
        cJSON_AddNumberToObject(root, "rate_in", gnss_status.rate_in);
        cJSON_AddNumberToObject(root, "rate_out", gnss_status.rate_out);
        
        if (gnss_status.last_read_result < 0) {
            cJSON_AddNumberToObject(root, "last_read_error", gnss_status.last_read_result);
        }
    } else {
        cJSON_AddBoolToObject(root, "initialized", false);
        cJSON_AddBoolToObject(root, "connected", false);
        cJSON_AddStringToObject(root, "error", "Failed to get status");
    }
    
    char *json_string = cJSON_Print(root);
    if (json_string != NULL) {
        // Publish to rtk/{device_type}/{mac}/gnss_status topic (MAC lowercase, no colons)
        char topic[TOPIC_MAX_LEN + 1];
        snprintf(topic, sizeof(topic), "rtk/%s/%s/gnss_status", device_type_str, mac_lower);
        int msg_id = esp_mqtt_client_publish(mqtt_client, topic, json_string, 0, 0, 0);
        ESP_LOGD(TAG, "Published GNSS status to %s, msg_id=%d", topic, msg_id);
        free(json_string);
    }
    
    cJSON_Delete(root);
}

// Status publishing task
static void mqtt_status_task(void *pvParameters) {
    uint32_t interval = config_get_u32(CONF_ITEM(KEY_CONFIG_MQTT_STATUS_INTERVAL));
    if (interval < MIN_STATUS_INTERVAL_MS) {
        interval = MIN_STATUS_INTERVAL_MS;
    }
    
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(interval));
        
        if (config_get_bool1(CONF_ITEM(KEY_CONFIG_MQTT_ACTIVE))) {
            mqtt_publish_status();
            mqtt_publish_gnss_status();
        }
    }
}

// Initialize MQTT service
void mqtt_init() {
    if (!config_get_bool1(CONF_ITEM(KEY_CONFIG_MQTT_ACTIVE))) {
        ESP_LOGI(TAG, "MQTT service disabled");
        return;
    }

    ESP_LOGI(TAG, "Initializing MQTT service");
    
    // Initialize OTA module with callbacks
    ota_init(ota_status_callback, ota_nmea_callback);
    
    // Create connection task pinned to CPU core 0 (PRO_CPU)
    xTaskCreatePinnedToCore(mqtt_connection_task, "mqtt_conn", 8192, NULL, TASK_PRIORITY_INTERFACE, &mqtt_task_handle, 0);
    // Lưu core ID (pinned to core 0)
    if (mqtt_task_handle != NULL) {
        mqtt_task_core = 0; // PRO_CPU (core 0)
    }
    
    // Create status publishing task pinned to CPU core 0 (PRO_CPU)
    xTaskCreatePinnedToCore(mqtt_status_task, "mqtt_status", 4096, NULL, TASK_PRIORITY_STATS, &mqtt_status_task_handle, 0);
    // Lưu core ID (pinned to core 0)
    if (mqtt_status_task_handle != NULL) {
        mqtt_status_task_core = 0; // PRO_CPU (core 0)
    }
}
