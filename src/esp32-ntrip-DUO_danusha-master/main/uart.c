/*
 * ESP32 NTRIP Duo - Модуль обработки UART
 * Основан на ESP32-XBee (https://github.com/nebkat/esp32-xbee)
 * Copyright (c) 2019 Nebojsa Cvetkovic.
 *
 * Обеспечивает обмен данными через UART для ESP32 NTRIP Duo:
 * - Получение RTK данных от базовой станции GNSS
 * - Отправка NMEA сообщений о состоянии системы
 * - Обработка системы событий чтения/записи
 * - Конфигурируемые параметры порта (скорость, пины, протокол)
 * - Статистика передачи данных
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <driver/uart.h>
#include <driver/gpio.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>
#include <protocol/nmea.h>
#include <stream_stats.h>

#include "uart.h"
#include "config.h"
#include "tasks.h"
#include "status_led.h"

static const char *TAG = "UART";                   // Тег для логирования UART модуля

// Определение баз событий для UART операций
ESP_EVENT_DEFINE_BASE(UART_EVENT_READ);            // События чтения данных с UART
ESP_EVENT_DEFINE_BASE(UART_EVENT_WRITE);           // События записи данных в UART

/// Регистрация обработчика событий чтения UART
/// @param event_handler Функция-обработчик, вызываемая при получении данных
void uart_register_read_handler(esp_event_handler_t event_handler) {
    ESP_ERROR_CHECK(esp_event_handler_register(UART_EVENT_READ, ESP_EVENT_ANY_ID, event_handler, NULL));
}

/// Отмена регистрации обработчика событий чтения UART
void uart_unregister_read_handler(esp_event_handler_t event_handler) {
    ESP_ERROR_CHECK(esp_event_handler_unregister(UART_EVENT_READ, ESP_EVENT_ANY_ID, event_handler));
}

/// Регистрация обработчика событий записи UART
/// @param event_handler Функция-обработчик, вызываемая при отправке данных
void uart_register_write_handler(esp_event_handler_t event_handler) {
    ESP_ERROR_CHECK(esp_event_handler_register(UART_EVENT_WRITE, ESP_EVENT_ANY_ID, event_handler, NULL));
}

/// Отмена регистрации обработчика событий записи UART
void uart_unregister_write_handler(esp_event_handler_t event_handler) {
    ESP_ERROR_CHECK(esp_event_handler_unregister(UART_EVENT_WRITE, ESP_EVENT_ANY_ID, event_handler));
}

static int uart_port = -1;
static bool uart_log_forward = false;
static bool event_loop_ready = false;  // Flag to track if event loop is ready

static stream_stats_handle_t stream_stats;
static status_led_handle_t uart_status_led = NULL;  // LED status cho UART
static uint32_t uart_last_data_time = 0;  // Thời gian nhận dữ liệu cuối cùng
static bool uart_has_data = false;  // Flag để track xem đã nhận dữ liệu chưa

static void uart_task(void *ctx);
static void uart_update_status_led(void);

void uart_init() {
    uart_log_forward = config_get_bool1(CONF_ITEM(KEY_CONFIG_UART_LOG_FORWARD));

    uart_port = config_get_u8(CONF_ITEM(KEY_CONFIG_UART_NUM));
    uint32_t baud_rate = config_get_u32(CONF_ITEM(KEY_CONFIG_UART_BAUD_RATE));
    uint8_t tx_pin = config_get_u8(CONF_ITEM(KEY_CONFIG_UART_TX_PIN));
    uint8_t rx_pin = config_get_u8(CONF_ITEM(KEY_CONFIG_UART_RX_PIN));
    uint8_t rts_pin = config_get_u8(CONF_ITEM(KEY_CONFIG_UART_RTS_PIN));
    uint8_t cts_pin = config_get_u8(CONF_ITEM(KEY_CONFIG_UART_CTS_PIN));

    // Validate UART port number
    if (uart_port >= UART_NUM_MAX) {
        ESP_LOGE(TAG, "Invalid UART port number: %d (max: %d)", uart_port, UART_NUM_MAX - 1);
        return;
    }

    // Validate pin numbers (ESP32-S3 has GPIO 0-48)
    #ifdef CONFIG_IDF_TARGET_ESP32S3
    if (tx_pin > 48 || rx_pin > 48) {
        ESP_LOGE(TAG, "Invalid GPIO pin numbers for ESP32-S3: TX=%d, RX=%d (max: 48)", tx_pin, rx_pin);
        return;
    }
    #endif

    ESP_LOGI(TAG, "Initializing UART port %d: baud=%lu, TX=GPIO%d, RX=GPIO%d, RTS=GPIO%d, CTS=GPIO%d", 
             uart_port, baud_rate, tx_pin, rx_pin, rts_pin, cts_pin);

    uart_hw_flowcontrol_t flow_ctrl;
    bool flow_ctrl_rts = config_get_bool1(CONF_ITEM(KEY_CONFIG_UART_FLOW_CTRL_RTS));
    bool flow_ctrl_cts = config_get_bool1(CONF_ITEM(KEY_CONFIG_UART_FLOW_CTRL_CTS));
    if (flow_ctrl_rts && flow_ctrl_cts) {
        flow_ctrl = UART_HW_FLOWCTRL_CTS_RTS;
        ESP_LOGI(TAG, "UART flow control: RTS+CTS enabled");
    } else if (flow_ctrl_rts) {
        flow_ctrl = UART_HW_FLOWCTRL_RTS;
        ESP_LOGI(TAG, "UART flow control: RTS enabled");
    } else if (flow_ctrl_cts) {
        flow_ctrl = UART_HW_FLOWCTRL_CTS;
        ESP_LOGI(TAG, "UART flow control: CTS enabled");
    } else {
        flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
        ESP_LOGI(TAG, "UART flow control: disabled");
    }

    uart_config_t uart_config = {
            .baud_rate = baud_rate,
            .data_bits = config_get_i8(CONF_ITEM(KEY_CONFIG_UART_DATA_BITS)),
            .parity = config_get_i8(CONF_ITEM(KEY_CONFIG_UART_PARITY)),
            .stop_bits = config_get_i8(CONF_ITEM(KEY_CONFIG_UART_STOP_BITS)),
            .flow_ctrl = flow_ctrl
    };
    
    ESP_LOGI(TAG, "UART config: data_bits=%d, parity=%d, stop_bits=%d", 
             uart_config.data_bits, uart_config.parity, uart_config.stop_bits);
    
    esp_err_t ret = uart_param_config(uart_port, &uart_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure UART parameters: %s", esp_err_to_name(ret));
        return;
    }
    
    ret = uart_set_pin(uart_port, tx_pin, rx_pin, rts_pin, cts_pin);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set UART pins: %s", esp_err_to_name(ret));
        return;
    }
    
    ret = uart_driver_install(uart_port, UART_BUFFER_SIZE, UART_BUFFER_SIZE, 0, NULL, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to install UART driver: %s", esp_err_to_name(ret));
        return;
    }

    // Flush any existing data in the UART buffer
    uart_flush(uart_port);
    
    // Verify UART is working by checking if we can get buffered data length
    size_t test_buffered = 0;
    esp_err_t test_err = uart_get_buffered_data_len(uart_port, &test_buffered);
    if (test_err == ESP_OK) {
        ESP_LOGI(TAG, "UART initialized successfully on port %d (buffered data check OK)", uart_port);
    } else {
        ESP_LOGW(TAG, "UART initialized on port %d but buffered data check failed: %s", 
                 uart_port, esp_err_to_name(test_err));
    }

    stream_stats = stream_stats_new("uart");
    
    // Log summary of UART configuration
    ESP_LOGI(TAG, "UART Configuration Summary:");
    ESP_LOGI(TAG, "  Port: %d", uart_port);
    ESP_LOGI(TAG, "  Baud Rate: %lu", baud_rate);
    ESP_LOGI(TAG, "  TX Pin: GPIO%d", tx_pin);
    ESP_LOGI(TAG, "  RX Pin: GPIO%d", rx_pin);
    ESP_LOGI(TAG, "  RTS Pin: GPIO%d", rts_pin);
    ESP_LOGI(TAG, "  CTS Pin: GPIO%d", cts_pin);
    ESP_LOGI(TAG, "  Flow Control: %s", 
             (flow_ctrl == UART_HW_FLOWCTRL_DISABLE) ? "Disabled" :
             (flow_ctrl == UART_HW_FLOWCTRL_RTS) ? "RTS" :
             (flow_ctrl == UART_HW_FLOWCTRL_CTS) ? "CTS" : "RTS+CTS");
    
    // Khởi tạo LED status cho UART - Đỏ (chưa có dữ liệu)
    // Format: 0xRRGGBBAA (Red, Green, Blue, Alpha)
    // Không tạo LED ở đây, sẽ tạo trong uart_task sau khi task bắt đầu
    uart_has_data = false;
    uart_last_data_time = 0;
    ESP_LOGI(TAG, "UART status LED will be initialized when task starts");
}

void uart_start_task(void) {
    // Verify UART port is valid before starting task
    if (uart_port < 0) {
        ESP_LOGE(TAG, "Cannot start UART task: invalid port %d", uart_port);
        return;
    }
    
    // Mark event loop as ready
    event_loop_ready = true;
    
    // Create UART task after event loop is ready
    BaseType_t task_result = xTaskCreate(uart_task, "uart_task", 8192, NULL, TASK_PRIORITY_UART, NULL);
    if (task_result == pdPASS) {
        ESP_LOGI(TAG, "UART task created successfully");
    } else {
        ESP_LOGE(TAG, "Failed to create UART task");
    }
}

// Cập nhật LED status dựa trên trạng thái UART
static void uart_update_status_led(void) {
    // Xóa LED cũ trước khi tạo mới
    if (uart_status_led != NULL) {
        status_led_remove(uart_status_led);
        uart_status_led = NULL;
    }
    
    uint32_t current_time = esp_timer_get_time() / 1000000; // seconds
    uint32_t time_since_last_data = 0;
    
    // Tính thời gian kể từ lần nhận dữ liệu cuối cùng
    if (uart_last_data_time > 0) {
        // Tránh overflow: nếu current_time < uart_last_data_time (có thể xảy ra khi reset timer)
        if (current_time >= uart_last_data_time) {
            time_since_last_data = current_time - uart_last_data_time;
        } else {
            time_since_last_data = UINT32_MAX; // Rất lâu rồi
        }
    } else {
        // Chưa nhận dữ liệu lần nào
        time_since_last_data = UINT32_MAX;
    }
    
    // Quyết định màu LED dựa trên trạng thái
    if (uart_has_data && uart_last_data_time > 0 && time_since_last_data < 5) {
        // Xanh lá: UART đang hoạt động tốt, có dữ liệu trong 5 giây gần đây
        uart_status_led = status_led_add(0x00FF0033, STATUS_LED_BLINK, 1000, 0, 0); // Xanh lá nhấp nháy chậm
        ESP_LOGD(TAG, "UART LED: Green (active, data < 5s ago)");
    } else if (uart_has_data && uart_last_data_time > 0 && time_since_last_data < 30) {
        // Vàng: Đã có dữ liệu nhưng lâu rồi (5-30 giây)
        uart_status_led = status_led_add(0xFFFF0033, STATUS_LED_BLINK, 500, 0, 0); // Vàng nhấp nháy
        ESP_LOGD(TAG, "UART LED: Yellow (data 5-30s ago)");
    } else if (uart_has_data && uart_last_data_time > 0) {
        // Cam: Đã có dữ liệu nhưng rất lâu rồi (>30 giây)
        uart_status_led = status_led_add(0xFF800033, STATUS_LED_BLINK, 200, 0, 0); // Cam nhấp nháy nhanh
        ESP_LOGD(TAG, "UART LED: Orange (data > 30s ago)");
    } else {
        // Đỏ: Chưa nhận được dữ liệu nào hoặc chưa khởi tạo
        uart_status_led = status_led_add(0xFF000033, STATUS_LED_BLINK, 200, 0, 0); // Đỏ nhấp nháy nhanh
        ESP_LOGD(TAG, "UART LED: Red (no data received)");
    }
}

static void uart_task(void *ctx) {
    uint8_t buffer[UART_BUFFER_SIZE];
    ESP_LOGI(TAG, "UART task started on port %d, waiting for data from GNSS module...", uart_port);
    
    // Verify UART port is valid
    if (uart_port < 0) {
        ESP_LOGE(TAG, "Invalid UART port: %d", uart_port);
        // Set LED to red (error)
        uart_update_status_led(); // Will set red LED
        vTaskDelete(NULL);
        return;
    }

    // Khởi tạo LED status lần đầu - Đỏ (chưa có dữ liệu)
    uart_update_status_led();
    
    uint32_t bytes_read_total = 0;
    uint32_t last_log_time = 0;
    uint32_t last_led_update_time = 0;

    while (true) {
        // Use uart_read_bytes with timeout - this is more reliable than checking buffered_len first
        // Timeout of 50ms allows the task to yield regularly while still being responsive
        int32_t len = uart_read_bytes(uart_port, buffer, sizeof(buffer), pdMS_TO_TICKS(50));
        
        if (len > 0) {
            bytes_read_total += len;
            uart_has_data = true;  // Đánh dấu đã nhận được dữ liệu
            uart_last_data_time = esp_timer_get_time() / 1000000; // seconds
            
            ESP_LOGD(TAG, "Read %ld bytes from UART (total: %lu)", (long)len, bytes_read_total);
            
            // Log periodically to confirm data is being read
            uint32_t current_time = esp_timer_get_time() / 1000000; // seconds
            if (current_time - last_log_time >= 10) { // Log every 10 seconds
                ESP_LOGI(TAG, "UART active: read %lu total bytes, last read: %ld bytes", 
                         bytes_read_total, (long)len);
                last_log_time = current_time;
            }
            
            // Cập nhật LED status khi nhận được dữ liệu
            if (current_time - last_led_update_time >= 1) { // Update LED every second
                uart_update_status_led();
                last_led_update_time = current_time;
            }
            
            stream_stats_increment(stream_stats, len, 0);

            // Only post event if event loop is ready
            if (event_loop_ready) {
                esp_err_t post_err = esp_event_post(UART_EVENT_READ, len, buffer, len, pdMS_TO_TICKS(10));
                if (post_err != ESP_OK) {
                    ESP_LOGW(TAG, "Failed to post UART read event: %s", esp_err_to_name(post_err));
                }
            } else {
                ESP_LOGW(TAG, "Event loop not ready, dropping %ld bytes", (long)len);
            }
        } else if (len == 0) {
            // No data available within timeout - this is normal, just continue
            // Cập nhật LED status định kỳ ngay cả khi không có dữ liệu
            uint32_t current_time = esp_timer_get_time() / 1000000; // seconds
            if (current_time - last_led_update_time >= 5) { // Update LED every 5 seconds when no data
                uart_update_status_led();
                last_led_update_time = current_time;
            }
        } else if (len < 0) {
            // Error reading from UART
            ESP_LOGE(TAG, "Error reading from UART port %d: %s", uart_port, esp_err_to_name((esp_err_t)len));
            // Set LED to red (error)
            if (uart_status_led != NULL) {
                status_led_remove(uart_status_led);
            }
            uart_status_led = status_led_add(0xFF000033, STATUS_LED_BLINK, 200, 0, 0); // Đỏ nhấp nháy nhanh
            vTaskDelay(pdMS_TO_TICKS(100)); // Wait longer on error before retrying
        }
        
        // Task yields CPU regularly via vTaskDelay in uart_read_bytes timeout
    }
}

void uart_inject(void *buf, size_t len) {
    // Only post event if event loop is ready
    if (event_loop_ready) {
        esp_event_post(UART_EVENT_READ, len,  buf, len, pdMS_TO_TICKS(10));
    }
}

int uart_log(char *buf, size_t len) {
    if (!uart_log_forward) return 0;
    return uart_write(buf, len);
}

int uart_nmea(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);

    char *nmea;
    nmea_vasprintf(&nmea, fmt, args);
    int l = uart_write(nmea, strlen(nmea));
    free(nmea);

    va_end(args);

    return l;
}

int uart_write(char *buf, size_t len) {
    if (uart_port < 0) return 0;
    if (len == 0) return 0;

    int written = uart_write_bytes(uart_port, buf, len);
    if (written < 0) return written;

    stream_stats_increment(stream_stats, 0, len);

    // Only post event if event loop is ready
    if (event_loop_ready) {
        esp_event_post(UART_EVENT_WRITE, len, buf, len, pdMS_TO_TICKS(10));
    }

    return written;
}
