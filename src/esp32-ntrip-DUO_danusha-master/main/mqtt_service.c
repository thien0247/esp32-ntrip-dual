#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#if defined(__has_include)
  #if __has_include("esp_crt_bundle.h")
    #include "esp_crt_bundle.h"
    #define HAVE_ESP_CRT_BUNDLE 1
  #else
    #define HAVE_ESP_CRT_BUNDLE 0
  #endif
#else
  /* Fallback if compiler doesn't support __has_include */
  #define HAVE_ESP_CRT_BUNDLE 0
#endif
#include "esp_chip_info.h"
#include "esp_task_wdt.h"
#include "driver/uart.h"
#include "mqtt_client.h"
#include "cJSON.h"
#include "config.h"
#include "stream_stats.h"
#include "wifi.h"
#include "esp_netif_ip_addr.h"
#include "uart.h"
#include "driver/uart.h"

// --- ĐỊNH NGHĨA ---
static const char *TAG = "MQTT_MGM";
extern config_t config;

// Cổng UART nối với GNSS (Check schematic của bạn, thường là 1 hoặc 2)
#define GNSS_UART_NUM UART_NUM_1 

static esp_mqtt_client_handle_t client = NULL;
static int retry_count = 0;
static int current_server_idx = 0; // 0: Primary, 1: Backup
static bool mqtt_connected = false; // Trạng thái kết nối MQTT
#define MAX_RETRIES 3

// Biến định danh
static char generated_client_id[64];
static char generated_username[13];
static char generated_password[13]; 

// --- HÀM HỖ TRỢ ---

// Lấy nguyên nhân reset
static const char* get_reset_reason_str() {
    esp_reset_reason_t reason = esp_reset_reason();
    switch (reason) {
        case ESP_RST_POWERON: return "PWR_ON";
        case ESP_RST_EXT:     return "PIN_RST";
        case ESP_RST_SW:      return "SOFT_RST";
        case ESP_RST_PANIC:   return "CRASH";
        case ESP_RST_INT_WDT: return "WDT_INT";
        case ESP_RST_TASK_WDT:return "WDT_TASK";
        case ESP_RST_BROWNOUT:return "LOW_VOLT";
        default:              return "UNKNOWN";
    }
}

// Sinh ID từ MAC (Chữ thường)
void generate_mqtt_auth_info() {
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);
    // User/Pass = MAC (lowercase)
    snprintf(generated_username, sizeof(generated_username), 
             "%02x%02x%02x%02x%02x%02x", 
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    strcpy(generated_password, generated_username);
    
    // ClientID = role + mac
    const char* role = (strlen(config.device_role) > 0) ? config.device_role : "base";
    snprintf(generated_client_id, sizeof(generated_client_id), "%s%s", role, generated_username);
    
    // Nếu device_name chưa được set, set mặc định = client_id
    if (strlen(config.device_name) == 0) {
        strncpy(config.device_name, generated_client_id, sizeof(config.device_name) - 1);
        config.device_name[sizeof(config.device_name) - 1] = '\0';
        config_save(&config);
        ESP_LOGI(TAG, "Device name set to default: %s", config.device_name);
    }
    
    // Log thông tin đăng nhập để debug
    ESP_LOGI(TAG, "MQTT Auth Info Generated:");
    ESP_LOGI(TAG, "  Client ID: %s", generated_client_id);
    ESP_LOGI(TAG, "  Username:  %s", generated_username);
    ESP_LOGI(TAG, "  Password:  %s", generated_password);
    ESP_LOGI(TAG, "  Role:      %s", role);
    ESP_LOGI(TAG, "  Name:      %s", config.device_name);
}

// Failover: Chuyển server
void switch_mqtt_server() {
    current_server_idx = 1 - current_server_idx; // Toggle 0 <-> 1
    const char* target = (current_server_idx == 0) ? config.mqtt_primary : config.mqtt_backup;
    
    // Fallback nếu config rỗng
    if (target == NULL || strlen(target) < 5) {
        target = (current_server_idx == 0) ? "mqtt://m.gnss.io.vn:1883" : "mqtt://m.ntrip.io.vn:1883";
    }
    ESP_LOGW(TAG, "Failover kích hoạt! Chuyển sang: %s", target);
    esp_mqtt_client_set_uri(client, target);
}

// Gửi lệnh Cold Start xuống GNSS (U-blox protocol)
void send_gnss_reset() {
    const uint8_t ubx_cold_start[] = {
        0xB5, 0x62, 0x06, 0x04, 0x04, 0x00, 
        0xFF, 0xB9, 0x00, 0x00, 
        0xC6, 0x8B 
    };
    uart_write_bytes(GNSS_UART_NUM, (const char*)ubx_cold_start, sizeof(ubx_cold_start));
    ESP_LOGW(TAG, "Sent GNSS Cold Start command");
}

// --- TASK OTA (Cập nhật Firmware) ---
void ota_task(void *pvParameter) {
    char *url = (char *)pvParameter;
    ESP_LOGW(TAG, "Starting OTA from: %s", url);

    esp_http_client_config_t config = {
        .url = url,
#if HAVE_ESP_CRT_BUNDLE
        .crt_bundle_attach = esp_crt_bundle_attach, // Tin tưởng SSL
#else
        .crt_bundle_attach = NULL,
#endif
        .timeout_ms = 30000,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t ota_config = { .http_config = &config };

    if (esp_https_ota(&ota_config) == ESP_OK) {
        ESP_LOGI(TAG, "OTA Success! Rebooting...");
        esp_restart();
    } else {
        ESP_LOGE(TAG, "OTA Failed!");
    }
    free(url);
    vTaskDelete(NULL);
}

// --- GỬI DỮ LIỆU ---
// Forward declaration
void mqtt_publish_static_info(void);

// --- XỬ LÝ LỆNH TỪ SERVER ---
void process_mqtt_command(const char *data, int len) {
    cJSON *root = cJSON_ParseWithLength(data, len);
    if (!root) return;

    cJSON *cmd = cJSON_GetObjectItem(root, "cmd");
    if (!cJSON_IsString(cmd)) { cJSON_Delete(root); return; }

    ESP_LOGI(TAG, "CMD Received: %s", cmd->valuestring);
    bool need_save = false;
    bool need_restart = false;

    // 1. RESTART ESP32
    if (strcmp(cmd->valuestring, "restart") == 0) {
        need_restart = true;
    }
    // 2. RESET GNSS
    else if (strcmp(cmd->valuestring, "reset_gnss") == 0) {
        send_gnss_reset();
    }
    // 3. SET MODE (Base/Rover)
    else if (strcmp(cmd->valuestring, "set_mode") == 0) {
        cJSON *role = cJSON_GetObjectItem(root, "role");
        if (cJSON_IsString(role)) {
            strncpy(config.device_role, role->valuestring, sizeof(config.device_role) - 1);
            need_save = true;
            need_restart = true;
        }
    }
    // 4. UPDATE OTA
    else if (strcmp(cmd->valuestring, "update") == 0) {
        cJSON *url = cJSON_GetObjectItem(root, "url");
        if (cJSON_IsString(url)) {
            xTaskCreate(ota_task, "ota", 8192, strdup(url->valuestring), 5, NULL);
        }
    }
    // 5. SET POSITION (Fixed Base)
    else if (strcmp(cmd->valuestring, "set_pos") == 0) {
        cJSON *lat = cJSON_GetObjectItem(root, "lat");
        cJSON *lon = cJSON_GetObjectItem(root, "lon");
        cJSON *alt = cJSON_GetObjectItem(root, "alt");
        if (cJSON_IsNumber(lat)) {
            config.fixed_lat = lat->valuedouble;
            config.fixed_lon = lon->valuedouble;
            config.fixed_alt = alt->valuedouble;
            need_save = true;
            need_restart = true;
        }
    }
    // 6. SET NAME (Device Name)
    else if (strcmp(cmd->valuestring, "set_name") == 0) {
        cJSON *name = cJSON_GetObjectItem(root, "name");
        if (cJSON_IsString(name) && strlen(name->valuestring) > 0) {
            strncpy(config.device_name, name->valuestring, sizeof(config.device_name) - 1);
            config.device_name[sizeof(config.device_name) - 1] = '\0';
            need_save = true;
            ESP_LOGI(TAG, "Device name changed to: %s", config.device_name);
            // Gửi lại thông tin static với tên mới
            mqtt_publish_static_info();
        }
    }
    // 7. ENABLE/DISABLE NTRIP A (Primary Server)
    else if (strcmp(cmd->valuestring, "ntrip_a") == 0) {
        cJSON *enable = cJSON_GetObjectItem(root, "enable");
        if (cJSON_IsBool(enable)) {
            bool enabled = cJSON_IsTrue(enable);
            config_set_bool1(KEY_CONFIG_NTRIP_SERVER_ACTIVE, enabled);
            config_commit();
            ESP_LOGI(TAG, "NTRIP A %s", enabled ? "enabled" : "disabled");
            need_restart = true; // Cần restart để áp dụng thay đổi
        }
    }
    // 8. ENABLE/DISABLE NTRIP B (Secondary Server)
    else if (strcmp(cmd->valuestring, "ntrip_b") == 0) {
        cJSON *enable = cJSON_GetObjectItem(root, "enable");
        if (cJSON_IsBool(enable)) {
            bool enabled = cJSON_IsTrue(enable);
            config_set_bool1(KEY_CONFIG_NTRIP_SERVER_2_ACTIVE, enabled);
            config_commit();
            ESP_LOGI(TAG, "NTRIP B %s", enabled ? "enabled" : "disabled");
            need_restart = true; // Cần restart để áp dụng thay đổi
        }
    }
    // 9. CONFIGURE NTRIP A (Primary Server)
    else if (strcmp(cmd->valuestring, "config_ntrip_a") == 0) {
        bool changed = false;
        
        cJSON *host = cJSON_GetObjectItem(root, "host");
        if (cJSON_IsString(host) && strlen(host->valuestring) > 0) {
            config_set_str(KEY_CONFIG_NTRIP_SERVER_HOST, (char *)host->valuestring);
            ESP_LOGI(TAG, "NTRIP A host: %s", host->valuestring);
            changed = true;
        }
        
        cJSON *port = cJSON_GetObjectItem(root, "port");
        if (cJSON_IsNumber(port) && port->valueint > 0 && port->valueint <= 65535) {
            config_set_u16(KEY_CONFIG_NTRIP_SERVER_PORT, (uint16_t)port->valueint);
            ESP_LOGI(TAG, "NTRIP A port: %d", port->valueint);
            changed = true;
        }
        
        cJSON *mountpoint = cJSON_GetObjectItem(root, "mountpoint");
        if (cJSON_IsString(mountpoint) && strlen(mountpoint->valuestring) > 0) {
            config_set_str(KEY_CONFIG_NTRIP_SERVER_MOUNTPOINT, (char *)mountpoint->valuestring);
            ESP_LOGI(TAG, "NTRIP A mountpoint: %s", mountpoint->valuestring);
            changed = true;
        }
        
        cJSON *username = cJSON_GetObjectItem(root, "username");
        if (cJSON_IsString(username)) {
            config_set_str(KEY_CONFIG_NTRIP_SERVER_USERNAME, (char *)username->valuestring);
            ESP_LOGI(TAG, "NTRIP A username: %s", username->valuestring);
            changed = true;
        }
        
        cJSON *password = cJSON_GetObjectItem(root, "password");
        if (cJSON_IsString(password)) {
            config_set_str(KEY_CONFIG_NTRIP_SERVER_PASSWORD, (char *)password->valuestring);
            ESP_LOGI(TAG, "NTRIP A password: ***");
            changed = true;
        }
        
        if (changed) {
            config_commit();
            ESP_LOGI(TAG, "NTRIP A configuration updated");
            need_restart = true;
        }
    }
    // 10. CONFIGURE NTRIP B (Secondary Server)
    else if (strcmp(cmd->valuestring, "config_ntrip_b") == 0) {
        bool changed = false;
        
        cJSON *host = cJSON_GetObjectItem(root, "host");
        if (cJSON_IsString(host) && strlen(host->valuestring) > 0) {
            config_set_str(KEY_CONFIG_NTRIP_SERVER_2_HOST, (char *)host->valuestring);
            ESP_LOGI(TAG, "NTRIP B host: %s", host->valuestring);
            changed = true;
        }
        
        cJSON *port = cJSON_GetObjectItem(root, "port");
        if (cJSON_IsNumber(port) && port->valueint > 0 && port->valueint <= 65535) {
            config_set_u16(KEY_CONFIG_NTRIP_SERVER_2_PORT, (uint16_t)port->valueint);
            ESP_LOGI(TAG, "NTRIP B port: %d", port->valueint);
            changed = true;
        }
        
        cJSON *mountpoint = cJSON_GetObjectItem(root, "mountpoint");
        if (cJSON_IsString(mountpoint) && strlen(mountpoint->valuestring) > 0) {
            config_set_str(KEY_CONFIG_NTRIP_SERVER_2_MOUNTPOINT, (char *)mountpoint->valuestring);
            ESP_LOGI(TAG, "NTRIP B mountpoint: %s", mountpoint->valuestring);
            changed = true;
        }
        
        cJSON *username = cJSON_GetObjectItem(root, "username");
        if (cJSON_IsString(username)) {
            config_set_str(KEY_CONFIG_NTRIP_SERVER_2_USERNAME, (char *)username->valuestring);
            ESP_LOGI(TAG, "NTRIP B username: %s", username->valuestring);
            changed = true;
        }
        
        cJSON *password = cJSON_GetObjectItem(root, "password");
        if (cJSON_IsString(password)) {
            config_set_str(KEY_CONFIG_NTRIP_SERVER_2_PASSWORD, (char *)password->valuestring);
            ESP_LOGI(TAG, "NTRIP B password: ***");
            changed = true;
        }
        
        if (changed) {
            config_commit();
            ESP_LOGI(TAG, "NTRIP B configuration updated");
            need_restart = true;
        }
    }
    // 11. ENABLE/DISABLE HOTSPOT (WiFi AP)
    else if (strcmp(cmd->valuestring, "hotspot") == 0) {
        cJSON *enable = cJSON_GetObjectItem(root, "enable");
        if (cJSON_IsBool(enable)) {
            bool enabled = cJSON_IsTrue(enable);
            config_set_bool1(KEY_CONFIG_WIFI_AP_ACTIVE, enabled);
            config_commit();
            ESP_LOGI(TAG, "Hotspot (WiFi AP) %s", enabled ? "enabled" : "disabled");
            need_restart = true; // Cần restart để áp dụng thay đổi
        }
    }
    // 12. CHECK GNSS STATUS
    else if (strcmp(cmd->valuestring, "check_gnss") == 0) {
        // Kiểm tra GNSS thông qua stream stats và UART buffer
        cJSON *response = cJSON_CreateObject();
        bool gnss_active = false;
        uint64_t total_bytes = 0;
        uint32_t rate_in = 0;
        int uart_buffer = 0;
        
        // Lấy thống kê từ UART stream
        stream_stats_handle_t stats = stream_stats_first();
        while (stats != NULL) {
            stream_stats_values_t values;
            stream_stats_values(stats, &values);
            // Tìm stream "uart" - stream này track data từ GNSS
            if (values.name != NULL && strcmp(values.name, "uart") == 0) {
                total_bytes = values.total_in; // Bytes nhận từ GNSS
                rate_in = (uint32_t)values.rate_in; // Tốc độ nhận (bytes/giây)
                if (total_bytes > 0 || rate_in > 0) {
                    gnss_active = true; // GNSS đang hoạt động nếu có data
                }
                break;
            }
            stats = stream_stats_next(stats);
        }
        
        // Kiểm tra UART buffer có data không
        uart_port_t uart_num = config_get_u8(CONF_ITEM(KEY_CONFIG_UART_NUM));
        size_t buffered_size = 0;
        if (uart_get_buffered_data_len(uart_num, &buffered_size) == ESP_OK) {
            uart_buffer = (int)buffered_size;
            if (uart_buffer > 0) {
                gnss_active = true; // Có data trong buffer
            }
        }
        
        // Gửi response
        cJSON_AddBoolToObject(response, "active", gnss_active);
        cJSON_AddNumberToObject(response, "total_bytes", (double)total_bytes);
        cJSON_AddNumberToObject(response, "rate_bps", (double)rate_in);
        cJSON_AddNumberToObject(response, "buffer_bytes", uart_buffer);
        cJSON_AddStringToObject(response, "status", gnss_active ? "OK" : "NO_DATA");
        
        char *json_response = cJSON_PrintUnformatted(response);
        char topic_response[128];
        snprintf(topic_response, sizeof(topic_response), "rtk/%s/%s/gnss_status", 
                 config.device_role, generated_username);
        
        esp_mqtt_client_publish(client, topic_response, json_response, 0, 0, 0);
        ESP_LOGI(TAG, "GNSS Status: %s (bytes: %llu, rate: %" PRIu32 " bps, buffer: %d)", 
                 gnss_active ? "ACTIVE" : "NO_DATA", total_bytes, rate_in, uart_buffer);
        
        free(json_response);
        cJSON_Delete(response);
    }

    if (need_save) config_save(&config);
    if (need_restart) {
        vTaskDelay(1000 / portTICK_PERIOD_MS);
        esp_restart();
    }
    cJSON_Delete(root);
}

// --- GỬI DỮ LIỆU ---

// Gửi thông tin TĨNH (1 lần khi connect)
void mqtt_publish_static_info() {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "id", generated_client_id);
    cJSON_AddStringToObject(root, "name", config.device_name);
    cJSON_AddStringToObject(root, "role", config.device_role);
    
    const esp_app_desc_t *app_desc = esp_app_get_description();
    cJSON_AddStringToObject(root, "fw", app_desc->version);
    cJSON_AddStringToObject(root, "build", app_desc->date);
    cJSON_AddStringToObject(root, "rst", get_reset_reason_str());
    
    // Lấy IP address từ WiFi
    wifi_sta_status_t wifi_status;
    wifi_sta_status(&wifi_status);
    if (wifi_status.connected && wifi_status.ip4_addr.addr != 0) {
        char ip_str[16];
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&wifi_status.ip4_addr));
        cJSON_AddStringToObject(root, "ip", ip_str);
    }

    char *json = cJSON_PrintUnformatted(root);
    char topic[128];
    snprintf(topic, sizeof(topic), "rtk/%s/%s/info", config.device_role, generated_username);
    
    // Retain = 1 (Lưu lại trên server)
    esp_mqtt_client_publish(client, topic, json, 0, 1, 1); 
    free(json);
    cJSON_Delete(root);
}

// Gửi thông tin ĐỘNG (Định kỳ)
void mqtt_publish_heartbeat() {
    if (!client) return;
    
    // Reset watchdog before starting work
    esp_task_wdt_reset();
    
    cJSON *root = cJSON_CreateObject();
    
    cJSON_AddNumberToObject(root, "uptime", esp_timer_get_time() / 1000000);
    cJSON_AddNumberToObject(root, "heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "min_heap", esp_get_minimum_free_heap_size());
    cJSON_AddStringToObject(root, "srv", (current_server_idx == 0) ? "PRIMARY" : "BACKUP");
    
    // Reset watchdog before potentially long operation
    esp_task_wdt_reset();
    
    // Thống kê NTRIP - Tính tổng bytes từ các stream stats
    uint64_t total_bytes = 0;
    stream_stats_handle_t stats = stream_stats_first();
    int stats_count = 0;
    while (stats != NULL) {
        stream_stats_values_t values;
        stream_stats_values(stats, &values);
        total_bytes += values.total_out; // Tổng bytes đã gửi đi
        stats = stream_stats_next(stats);
        stats_count++;
        
        // Reset watchdog every 10 stats to prevent timeout during long iteration
        if (stats_count % 10 == 0) {
            esp_task_wdt_reset();
        }
    }
    if (total_bytes > 0) {
        cJSON_AddNumberToObject(root, "bytes", (double)total_bytes);
    }

    // Reset watchdog before WiFi operation
    esp_task_wdt_reset();
    
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        cJSON_AddNumberToObject(root, "rssi", ap_info.rssi);
    }

    // Reset watchdog before JSON operations
    esp_task_wdt_reset();
    
    char *json = cJSON_PrintUnformatted(root);
    char topic[128];
    snprintf(topic, sizeof(topic), "rtk/%s/%s/status", config.device_role, generated_username);
    
    // Reset watchdog before MQTT publish (may block)
    esp_task_wdt_reset();
    
    // Retain = 0 (Không lưu)
    esp_mqtt_client_publish(client, topic, json, 0, 0, 0);
    
    // Reset watchdog after publish
    esp_task_wdt_reset();
    
    free(json);
    cJSON_Delete(root);
}

// Task chạy Heartbeat định kỳ
void mqtt_heartbeat_task(void *pvParameters) {
    // Đăng ký Watchdog cho Task này
    esp_task_wdt_add(NULL);
    
    // Đợi MQTT kết nối trước khi bắt đầu gửi heartbeat
    while (!mqtt_connected) {
        esp_task_wdt_reset(); // Reset watchdog trong khi đợi
        vTaskDelay(1000 / portTICK_PERIOD_MS); // Đợi 1 giây
    }
    
    int interval = (config.mqtt_interval > 0) ? config.mqtt_interval : 30;
    
    while (1) {
        // Reset Watchdog TRƯỚC khi thực hiện công việc
        esp_task_wdt_reset();
        
        // Chỉ gửi heartbeat nếu đã kết nối
        if (mqtt_connected && client) {
            mqtt_publish_heartbeat(); // Function will reset watchdog internally
        } else {
            // If not connected, still reset watchdog
            esp_task_wdt_reset();
        }
        
        // Reset Watchdog SAU khi hoàn thành, trước khi delay
        esp_task_wdt_reset();
        
        // Delay with periodic watchdog resets for long intervals
        // Chia delay thành các chunk nhỏ để reset watchdog thường xuyên
        int delay_remaining_ms = interval * 1000;
        const int delay_chunk_ms = 2000; // Reset watchdog mỗi 2 giây
        
        while (delay_remaining_ms > 0) {
            int current_chunk = (delay_remaining_ms > delay_chunk_ms) ? delay_chunk_ms : delay_remaining_ms;
            vTaskDelay(pdMS_TO_TICKS(current_chunk));
            esp_task_wdt_reset(); // Reset watchdog sau mỗi chunk
            delay_remaining_ms -= current_chunk;
        }
    }
}

// --- SỰ KIỆN MQTT ---
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
    esp_mqtt_event_handle_t event = event_data;
    
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_BEFORE_CONNECT:
        ESP_LOGI(TAG, "MQTT: Attempting to connect...");
        break;
        
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "✅ MQTT Connected to Server %d", current_server_idx);
        retry_count = 0;
        mqtt_connected = true; // Đánh dấu đã kết nối
        
        // Subscribe topic CMD
        char topic_cmd[128];
        snprintf(topic_cmd, sizeof(topic_cmd), "rtk/%s/%s/cmd", config.device_role, generated_username);
        esp_mqtt_client_subscribe(client, topic_cmd, 0);
        ESP_LOGI(TAG, "Subscribed to: %s", topic_cmd);
        
        // Gửi thông tin Tĩnh ngay lập tức
        mqtt_publish_static_info();
        break;

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "⚠️ MQTT Disconnected (retry %d/%d)", retry_count + 1, MAX_RETRIES);
        mqtt_connected = false; // Đánh dấu đã ngắt kết nối
        retry_count++;
        if (retry_count >= MAX_RETRIES) {
            retry_count = 0;
            switch_mqtt_server();
        }
        break;

    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "❌ MQTT Error:");
        if (event->error_handle) {
            ESP_LOGE(TAG, "  Error type: %d", event->error_handle->error_type);
            ESP_LOGE(TAG, "  Error code: %d", event->error_handle->connect_return_code);
            if (event->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_BAD_USERNAME) {
                ESP_LOGE(TAG, "  ⚠️ AUTH FAILED! Check username/password on server");
                ESP_LOGE(TAG, "  Expected Username: %s", generated_username);
                ESP_LOGE(TAG, "  Expected Password: %s", generated_password);
            } else if (event->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED) {
                ESP_LOGE(TAG, "  ⚠️ NOT AUTHORIZED! Check permissions on server");
            } else if (event->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_ID_REJECTED) {
                ESP_LOGE(TAG, "  ⚠️ CLIENT ID REJECTED! Current ID: %s", generated_client_id);
            }
        }
        break;
        
    case MQTT_EVENT_DATA:
        ESP_LOGI(TAG, "MQTT Data received on topic: %.*s", event->topic_len, event->topic);
        process_mqtt_command(event->data, event->data_len);
        break;
        
    case MQTT_EVENT_SUBSCRIBED:
        ESP_LOGI(TAG, "MQTT Subscribed to topic: %.*s", event->topic_len, event->topic);
        break;
        
    case MQTT_EVENT_UNSUBSCRIBED:
        ESP_LOGI(TAG, "MQTT Unsubscribed from topic: %.*s", event->topic_len, event->topic);
        break;
        
    case MQTT_EVENT_PUBLISHED:
        ESP_LOGD(TAG, "MQTT Published to topic: %.*s", event->topic_len, event->topic);
        break;
        
    default: 
        ESP_LOGD(TAG, "MQTT Event: %ld", (long)event_id);
        break;
    }
}

// --- KHỞI ĐỘNG DỊCH VỤ ---
void mqtt_service_start(void) {
    if (config.mqtt_enable == 0) {
        ESP_LOGI(TAG, "MQTT is disabled in config");
        return;
    }

    generate_mqtt_auth_info();
    
    // LWT (Di chúc) - Báo Offline ngay khi mất điện
    char topic_lwt[128];
    snprintf(topic_lwt, sizeof(topic_lwt), "rtk/%s/%s/status", config.device_role, generated_username);

    const char* uri = (strlen(config.mqtt_primary) > 5) ? config.mqtt_primary : "mqtt://m.gnss.io.vn:1883";
    ESP_LOGI(TAG, "Connecting to MQTT broker: %s", uri);

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = uri,
        .credentials.client_id = generated_client_id,
        .credentials.username = generated_username,
        .credentials.authentication.password = generated_password,
        .network.reconnect_timeout_ms = 5000,
        .session.last_will.topic = topic_lwt,
        .session.last_will.msg = "{\"state\":\"OFFLINE\"}",
        .session.last_will.qos = 1,
        .session.last_will.retain = 1
    };

    client = esp_mqtt_client_init(&mqtt_cfg);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize MQTT client!");
        return;
    }
    
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, client);
    esp_err_t err = esp_mqtt_client_start(client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start MQTT client! Error: %s", esp_err_to_name(err));
        return;
    }
    
    ESP_LOGI(TAG, "MQTT client started, waiting for connection...");

    // Tạo Task Heartbeat, ghim vào Core 0 để không ảnh hưởng NTRIP (Core 1)
    xTaskCreatePinnedToCore(mqtt_heartbeat_task, "mqtt_beat", 4096, NULL, 3, NULL, 0);
}