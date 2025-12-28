/*
 * ESP32 NTRIP Duo - OTA Update Module
 * 
 * Implements Over-The-Air firmware update functionality:
 * - HTTPS OTA support
 * - Progress tracking and reporting
 * - Retry mechanism
 * - Status callbacks for MQTT/UART integration
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <inttypes.h>
#include <ctype.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_https_ota.h>
#include <esp_http_client.h>
#include <esp_ota_ops.h>
#include <esp_app_format.h>
#include <esp_image_format.h>
#include "ota.h"
#include "tasks.h"
#include "uart.h"

static const char *TAG = "OTA";

// Callback functions
static ota_status_callback_t status_callback = NULL;
static ota_nmea_callback_t nmea_callback = NULL;

// OTA task handle
static TaskHandle_t ota_task_handle = NULL;

// Biến static để track progress OTA
static int ota_total_bytes = 0;
static int ota_received_bytes = 0;
static int ota_last_percent = -1;
static int ota_http_total_bytes = 0;  // Cho HTTP OTA manual
static int ota_http_received_bytes = 0;  // Cho HTTP OTA manual
static int ota_http_last_percent = -1;  // Cho HTTP OTA manual

/**
 * @brief Callback để gửi thông tin tiến trình OTA.
 */
static esp_err_t ota_http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id) {
        case HTTP_EVENT_ERROR:
            ESP_LOGD(TAG, "HTTP_EVENT_ERROR");
            break;
        case HTTP_EVENT_ON_CONNECTED:
            ESP_LOGI(TAG, "OTA: Đã kết nối đến server");
            if (status_callback) {
                status_callback("progress", "Đã kết nối đến server, bắt đầu tải firmware...");
            }
            ota_received_bytes = 0;
            ota_total_bytes = 0;
            ota_last_percent = -1;
            break;
        case HTTP_EVENT_HEADER_SENT:
            ESP_LOGD(TAG, "HTTP_EVENT_HEADER_SENT");
            break;
        case HTTP_EVENT_ON_HEADER:
            if (evt->header_key && evt->header_value) {
                // Kiểm tra Content-Length header (không phân biệt hoa thường)
                const char *key = evt->header_key;
                if (strlen(key) == 14 && 
                    tolower(key[0]) == 'c' && tolower(key[1]) == 'o' && tolower(key[2]) == 'n' &&
                    tolower(key[3]) == 't' && tolower(key[4]) == 'e' && tolower(key[5]) == 'n' &&
                    tolower(key[6]) == 't' && key[7] == '-' &&
                    tolower(key[8]) == 'l' && tolower(key[9]) == 'e' && tolower(key[10]) == 'n' &&
                    tolower(key[11]) == 'g' && tolower(key[12]) == 't' && tolower(key[13]) == 'h') {
                    ota_total_bytes = atoi(evt->header_value);
                    ESP_LOGI(TAG, "OTA: Kích thước firmware: %d bytes", ota_total_bytes);
                }
            }
            break;
        case HTTP_EVENT_ON_DATA:
            if (!esp_http_client_is_chunked_response(evt->client)) {
                ota_received_bytes += evt->data_len;
                if (ota_total_bytes > 0) {
                    int percent = (ota_received_bytes * 100) / ota_total_bytes;
                    // Chỉ gửi khi phần trăm thay đổi đáng kể (mỗi 10%)
                    if (percent != ota_last_percent && (percent % 10 == 0 || percent == 100)) {
                        char progress_msg[80];
                        snprintf(progress_msg, sizeof(progress_msg), "Đang tải firmware: %d%% (%d/%d bytes)", 
                                percent, ota_received_bytes, ota_total_bytes);
                        if (status_callback) {
                            status_callback("progress", progress_msg);
                        }
                        ESP_LOGI(TAG, "OTA Progress: %s", progress_msg);
                        ota_last_percent = percent;
                    }
                } else {
                    // Nếu không có Content-Length, chỉ log số bytes đã nhận
                    if (ota_received_bytes % 100000 == 0) { // Mỗi 100KB
                        char progress_msg[64];
                        snprintf(progress_msg, sizeof(progress_msg), "Đang tải firmware: %d bytes", ota_received_bytes);
                        if (status_callback) {
                            status_callback("progress", progress_msg);
                        }
                    }
                }
            }
            break;
        case HTTP_EVENT_ON_FINISH:
            ESP_LOGI(TAG, "OTA: Đã tải xong firmware (%d bytes), đang xác minh...", ota_received_bytes);
            if (status_callback) {
                status_callback("progress", "Đã tải xong firmware, đang xác minh và ghi vào flash...");
            }
            break;
        case HTTP_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "HTTP_EVENT_DISCONNECTED");
            break;
        default:
            break;
    }
    return ESP_OK;
}

/**
 * @brief Thực hiện HTTP OTA update (không dùng HTTPS)
 * 
 * @param http_config HTTP client configuration
 * @return esp_err_t ESP_OK nếu thành công
 */
static esp_err_t ota_perform_http_update(esp_http_client_config_t *http_config)
{
    esp_http_client_handle_t client = esp_http_client_init(http_config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize HTTP client");
        return ESP_FAIL;
    }

    // Get current running partition to ensure we don't overwrite it
    const esp_partition_t *running_partition = esp_ota_get_running_partition();
    if (running_partition == NULL) {
        ESP_LOGE(TAG, "Failed to get running partition");
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Currently running from partition: subtype %d at offset 0x%" PRIx32,
             running_partition->subtype, running_partition->address);

    // Get OTA update partition (will be the other partition, not the running one)
    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    if (update_partition == NULL) {
        ESP_LOGE(TAG, "No OTA partition available");
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    // Double-check: ensure update partition is different from running partition
    if (update_partition->address == running_partition->address) {
        ESP_LOGE(TAG, "Error: Update partition is the same as running partition!");
        ESP_LOGE(TAG, "Update partition: subtype %d at 0x%" PRIx32,
                 update_partition->subtype, update_partition->address);
        ESP_LOGE(TAG, "Running partition: subtype %d at 0x%" PRIx32,
                 running_partition->subtype, running_partition->address);
        esp_http_client_cleanup(client);
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "Writing to partition subtype %d at offset 0x%" PRIx32, 
             update_partition->subtype, update_partition->address);
    ESP_LOGI(TAG, "This ensures we won't overwrite the running firmware");

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_partition, OTA_SIZE_UNKNOWN, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed (%s)", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    // Perform HTTP GET request with retry logic for connection
    const int max_connect_retries = 3;
    int connect_retry_count = 0;
    err = ESP_FAIL;
    
    while (connect_retry_count < max_connect_retries) {
        ESP_LOGI(TAG, "Attempting to connect to server (attempt %d/%d)...", 
                 connect_retry_count + 1, max_connect_retries);
        
        err = esp_http_client_open(client, 0);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Successfully connected to server");
            break;
        }
        
        ESP_LOGW(TAG, "Failed to open HTTP connection (attempt %d/%d): %s (%d)", 
                 connect_retry_count + 1, max_connect_retries, esp_err_to_name(err), err);
        
        if (err == ESP_ERR_HTTP_CONNECT) {
            // Specific handling for connection errors
            ESP_LOGE(TAG, "Connection error - possible causes:");
            ESP_LOGE(TAG, "  1. DNS resolution failed");
            ESP_LOGE(TAG, "  2. Server is unreachable");
            ESP_LOGE(TAG, "  3. Network connectivity issues");
            ESP_LOGE(TAG, "  4. Firewall blocking connection");
        }
        
        connect_retry_count++;
        if (connect_retry_count < max_connect_retries) {
            ESP_LOGI(TAG, "Retrying connection in 2 seconds...");
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }
    
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open HTTP connection after %d attempts: %s", 
                 max_connect_retries, esp_err_to_name(err));
        esp_ota_abort(ota_handle);
        esp_http_client_cleanup(client);
        return err;
    }

    int content_length = esp_http_client_fetch_headers(client);
    ESP_LOGI(TAG, "Content Length: %d", content_length);
    
    // Initialize progress tracking
    ota_http_total_bytes = content_length;
    ota_http_received_bytes = 0;
    ota_http_last_percent = -1;
    
    if (status_callback && content_length > 0) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Kích thước firmware: %d bytes", content_length);
        status_callback("progress", msg);
    }

    // Read data and write to OTA partition
    char ota_write_data[1024];
    int binary_file_length = 0;
    bool image_header_was_checked = false;

    while (true) {
        int data_read = esp_http_client_read(client, ota_write_data, sizeof(ota_write_data));
        if (data_read < 0) {
            ESP_LOGE(TAG, "Error: esp_http_client_read failed");
            esp_ota_abort(ota_handle);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            return ESP_FAIL;
        } else if (data_read > 0) {
            if (image_header_was_checked == false) {
                esp_app_desc_t new_app_info;
                if (data_read > sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t)) {
                    // Check first byte of image
                    esp_app_desc_t *new_app_info_ptr = (esp_app_desc_t *)(ota_write_data + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
                    memcpy(&new_app_info, new_app_info_ptr, sizeof(esp_app_desc_t));
                    ESP_LOGI(TAG, "New firmware version: %s", new_app_info.version);

                    const esp_app_desc_t *running_app_info = esp_app_get_description();
                    ESP_LOGI(TAG, "Running firmware version: %s", running_app_info->version);

                    image_header_was_checked = true;

                    err = esp_ota_write(ota_handle, (const void *)ota_write_data, data_read);
                } else {
                    ESP_LOGE(TAG, "Received package is not fit len");
                    esp_ota_abort(ota_handle);
                    esp_http_client_close(client);
                    esp_http_client_cleanup(client);
                    return ESP_FAIL;
                }
            } else {
                err = esp_ota_write(ota_handle, (const void *)ota_write_data, data_read);
            }
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_write failed (%s)", esp_err_to_name(err));
                if (status_callback) {
                    char error_msg[128];
                    snprintf(error_msg, sizeof(error_msg), "Lỗi ghi firmware: %s", esp_err_to_name(err));
                    status_callback("error", error_msg);
                }
                esp_ota_abort(ota_handle);
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                return err;
            }
            binary_file_length += data_read;
            ota_http_received_bytes += data_read;
            
            // Update progress (mỗi 10% hoặc mỗi 100KB)
            if (ota_http_total_bytes > 0) {
                int percent = (ota_http_received_bytes * 100) / ota_http_total_bytes;
                if (percent != ota_http_last_percent && (percent % 10 == 0 || percent == 100)) {
                    char progress_msg[80];
                    snprintf(progress_msg, sizeof(progress_msg), "Đang tải firmware: %d%% (%d/%d bytes)", 
                            percent, ota_http_received_bytes, ota_http_total_bytes);
                    if (status_callback) {
                        status_callback("progress", progress_msg);
                    }
                    ESP_LOGI(TAG, "OTA Progress: %s", progress_msg);
                    ota_http_last_percent = percent;
                }
            } else {
                // Nếu không có Content-Length, gửi update mỗi 100KB
                if (ota_http_received_bytes % 100000 == 0) {
                    char progress_msg[64];
                    snprintf(progress_msg, sizeof(progress_msg), "Đang tải firmware: %d bytes", ota_http_received_bytes);
                    if (status_callback) {
                        status_callback("progress", progress_msg);
                    }
                }
            }
            
            ESP_LOGD(TAG, "Written image length %d", binary_file_length);
        } else if (data_read == 0) {
            ESP_LOGI(TAG, "Connection closed");
            break;
        }
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    ESP_LOGI(TAG, "Total binary data length writen: %d", binary_file_length);
    
    if (status_callback) {
        status_callback("progress", "Đã tải xong firmware, đang xác minh và ghi vào flash...");
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        if (err == ESP_ERR_OTA_VALIDATE_FAILED) {
            ESP_LOGE(TAG, "Image validation failed, image is corrupted");
            if (status_callback) {
                status_callback("error", "Xác minh firmware thất bại, file có thể bị hỏng");
            }
        } else {
            ESP_LOGE(TAG, "esp_ota_end failed (%s)!", esp_err_to_name(err));
            if (status_callback) {
                char error_msg[128];
                snprintf(error_msg, sizeof(error_msg), "Lỗi kết thúc OTA: %s", esp_err_to_name(err));
                status_callback("error", error_msg);
            }
        }
        return err;
    }

    // Verify the partition state before setting it as boot partition
    ESP_LOGI(TAG, "Firmware written successfully, validating partition...");
    esp_ota_img_states_t ota_state;
    err = esp_ota_get_state_partition(update_partition, &ota_state);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Partition state: %d (0=VALID, 1=INVALID, 2=ABORTED, 3=PENDING_VERIFY, 4=UNDEFINED)", ota_state);
        // Check if partition is in invalid state
        if (ota_state == ESP_OTA_IMG_INVALID || ota_state == ESP_OTA_IMG_ABORTED) {
            ESP_LOGE(TAG, "Partition is in invalid state (%d), cannot set as boot partition", ota_state);
            if (status_callback) {
                status_callback("error", "Firmware không hợp lệ, không thể khởi động từ partition này");
            }
            return ESP_ERR_OTA_VALIDATE_FAILED;
        }
        // Only allow VALID or PENDING_VERIFY states
        if (ota_state != ESP_OTA_IMG_VALID && ota_state != ESP_OTA_IMG_PENDING_VERIFY) {
            ESP_LOGW(TAG, "Partition state is %d (not VALID or PENDING_VERIFY), but continuing...", ota_state);
        }
    }

    // Set the new partition as boot partition
    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed (%s)!", esp_err_to_name(err));
        if (status_callback) {
            char error_msg[128];
            snprintf(error_msg, sizeof(error_msg), "Lỗi thiết lập boot partition: %s", esp_err_to_name(err));
            status_callback("error", error_msg);
        }
        return err;
    }

    // Verify boot partition was set correctly
    const esp_partition_t *boot_partition = esp_ota_get_boot_partition();
    if (boot_partition != NULL && boot_partition->address == update_partition->address) {
        ESP_LOGI(TAG, "Boot partition set successfully to subtype %d at 0x%" PRIx32,
                 boot_partition->subtype, boot_partition->address);
        ESP_LOGI(TAG, "Device will boot from this partition after restart");
    } else {
        ESP_LOGW(TAG, "Warning: Boot partition verification failed");
        ESP_LOGW(TAG, "Expected: 0x%" PRIx32 ", Got: 0x%" PRIx32,
                 update_partition->address,
                 boot_partition != NULL ? boot_partition->address : 0);
    }

    ESP_LOGI(TAG, "Prepare to restart system!");
    
    if (status_callback) {
        status_callback("progress", "Firmware đã được cài đặt thành công, chuẩn bị khởi động lại...");
    }

    return ESP_OK;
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
    
    if (nmea_callback) {
        nmea_callback("$PESP,OTA,START,%s", url);
    }
    
    if (status_callback) {
        status_callback("progress", "Bắt đầu cập nhật OTA");
    }

    // Kiểm tra xem URL là HTTP hay HTTPS
    bool is_https = (strncmp(url, "https://", 8) == 0);
    bool is_http = (strncmp(url, "http://", 7) == 0);
    
    if (!is_https && !is_http) {
        ESP_LOGE(TAG, "URL không hợp lệ, phải bắt đầu bằng http:// hoặc https://");
        char error_msg[128];
        snprintf(error_msg, sizeof(error_msg), "URL không hợp lệ: %s", url);
        if (nmea_callback) {
            nmea_callback("$PESP,OTA,FAIL,INVALID_URL");
        }
        if (status_callback) {
            status_callback("error", error_msg);
        }
        free(url);
        ota_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    esp_http_client_config_t http_config = {
        .url = url,
        .timeout_ms = 60000,  // Timeout cho toàn bộ request và kết nối (60s)
        .keep_alive_enable = true,
        .event_handler = ota_http_event_handler,
        .skip_cert_common_name_check = false,  // Cho HTTPS
    };

    esp_err_t ret = ESP_FAIL;
    const int max_retries = 3;

    for (int retry_count = 0; retry_count < max_retries; retry_count++) {
        if (is_https) {
            // Sử dụng HTTPS OTA
            esp_https_ota_config_t ota_config = {
                .http_config = &http_config,
            };
            ret = esp_https_ota(&ota_config);
        } else if (is_http) {
            // Sử dụng HTTP OTA (manual implementation)
            ESP_LOGI(TAG, "Starting HTTP OTA update...");
            ret = ota_perform_http_update(&http_config);
        } else {
            ESP_LOGE(TAG, "Invalid URL protocol");
            ret = ESP_ERR_INVALID_ARG;
            break;
        }

        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "Cập nhật OTA thành công, đang khởi động lại...");
            if (nmea_callback) {
                nmea_callback("$PESP,OTA,SUCCESS");
            }
            if (status_callback) {
                status_callback("ok", "Cập nhật OTA thành công, thiết bị sẽ khởi động lại");
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
            esp_restart();
        } else {
            ESP_LOGW(TAG, "Cập nhật OTA thất bại (lần thử %d/%d): %s", retry_count + 1, max_retries, esp_err_to_name(ret));
            if (retry_count < max_retries - 1) {
                char retry_msg[64];
                snprintf(retry_msg, sizeof(retry_msg), "Thử lại lần %d/%d sau 5 giây...", retry_count + 2, max_retries);
                if (status_callback) {
                    status_callback("progress", retry_msg);
                }
                ESP_LOGI(TAG, "Thử lại sau 5 giây...");
                vTaskDelay(pdMS_TO_TICKS(5000));
            }
        }
    }

    ESP_LOGE(TAG, "Cập nhật OTA thất bại sau %d lần thử.", max_retries);
    char error_msg[128];
    snprintf(error_msg, sizeof(error_msg), "Cập nhật OTA thất bại sau %d lần thử: %s", max_retries, esp_err_to_name(ret));
    if (nmea_callback) {
        nmea_callback("$PESP,OTA,FAIL,%s", esp_err_to_name(ret));
    }
    if (status_callback) {
        status_callback("error", error_msg);
    }

    // Dọn dẹp
    free(url);
    ota_task_handle = NULL;
    vTaskDelete(NULL);
}

void ota_init(ota_status_callback_t status_cb, ota_nmea_callback_t nmea_cb)
{
    status_callback = status_cb;
    nmea_callback = nmea_cb;
    ESP_LOGI(TAG, "OTA module initialized");
}

bool ota_start(const char *url)
{
    if (ota_task_handle != NULL) {
        ESP_LOGW(TAG, "OTA đang chạy, không thể bắt đầu OTA mới");
        return false;
    }

    if (url == NULL || strlen(url) == 0) {
        ESP_LOGE(TAG, "URL không hợp lệ");
        return false;
    }

    char *url_copy = strdup(url);
    if (url_copy == NULL) {
        ESP_LOGE(TAG, "Không thể cấp phát bộ nhớ cho URL OTA");
        return false;
    }

    BaseType_t result = xTaskCreate(ota_task, "ota_task", 8192, url_copy, TASK_PRIORITY_INTERFACE, &ota_task_handle);
    if (result != pdPASS) {
        ESP_LOGE(TAG, "Không thể tạo OTA task");
        free(url_copy);
        return false;
    }

    return true;
}

bool ota_is_running(void)
{
    return (ota_task_handle != NULL);
}

TaskHandle_t ota_get_task_handle(void)
{
    return ota_task_handle;
}

