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
#include <string.h>
#include <inttypes.h>
#include <protocol/nmea.h>
#include <stream_stats.h>

#include "uart.h"
#include "config.h"
#include "tasks.h"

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
static int32_t last_read_result = 0;  // Last UART read operation result

static stream_stats_handle_t stream_stats;

static void uart_task(void *ctx);

void uart_init() {
    uart_log_forward = config_get_bool1(CONF_ITEM(KEY_CONFIG_UART_LOG_FORWARD));

    uart_port = config_get_u8(CONF_ITEM(KEY_CONFIG_UART_NUM));
    ESP_LOGI(TAG, "Initializing UART port %d", uart_port);

    uart_hw_flowcontrol_t flow_ctrl;
    bool flow_ctrl_rts = config_get_bool1(CONF_ITEM(KEY_CONFIG_UART_FLOW_CTRL_RTS));
    bool flow_ctrl_cts = config_get_bool1(CONF_ITEM(KEY_CONFIG_UART_FLOW_CTRL_CTS));
    if (flow_ctrl_rts && flow_ctrl_cts) {
        flow_ctrl = UART_HW_FLOWCTRL_CTS_RTS;
    } else if (flow_ctrl_rts) {
        flow_ctrl = UART_HW_FLOWCTRL_RTS;
    } else if (flow_ctrl_cts) {
        flow_ctrl = UART_HW_FLOWCTRL_CTS;
    } else {
        flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    }

    uart_config_t uart_config = {
            .baud_rate = config_get_u32(CONF_ITEM(KEY_CONFIG_UART_BAUD_RATE)),
            .data_bits = config_get_i8(CONF_ITEM(KEY_CONFIG_UART_DATA_BITS)),
            .parity = config_get_i8(CONF_ITEM(KEY_CONFIG_UART_PARITY)),
            .stop_bits = config_get_i8(CONF_ITEM(KEY_CONFIG_UART_STOP_BITS)),
            .flow_ctrl = flow_ctrl
    };
    ESP_ERROR_CHECK(uart_param_config(uart_port, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(
            uart_port,
            config_get_u8(CONF_ITEM(KEY_CONFIG_UART_TX_PIN)),
            config_get_u8(CONF_ITEM(KEY_CONFIG_UART_RX_PIN)),
            config_get_u8(CONF_ITEM(KEY_CONFIG_UART_RTS_PIN)),
            config_get_u8(CONF_ITEM(KEY_CONFIG_UART_CTS_PIN))
    ));
    ESP_ERROR_CHECK(uart_driver_install(uart_port, UART_BUFFER_SIZE, UART_BUFFER_SIZE, 0, NULL, 0));

    stream_stats = stream_stats_new("uart");

    ESP_LOGI(TAG, "UART initialized: port=%d, baud=%d, tx_pin=%d, rx_pin=%d, rts_pin=%d, cts_pin=%d",
             uart_port, uart_config.baud_rate,
             config_get_u8(CONF_ITEM(KEY_CONFIG_UART_TX_PIN)),
             config_get_u8(CONF_ITEM(KEY_CONFIG_UART_RX_PIN)),
             config_get_u8(CONF_ITEM(KEY_CONFIG_UART_RTS_PIN)),
             config_get_u8(CONF_ITEM(KEY_CONFIG_UART_CTS_PIN)));

    xTaskCreate(uart_task, "uart_task", 8192, NULL, TASK_PRIORITY_UART, NULL);
}

static void uart_task(void *ctx) {
    uint8_t buffer[UART_BUFFER_SIZE];
    uint32_t total_bytes_received = 0;
    uint32_t last_log_time = 0;

    ESP_LOGI(TAG, "UART task started, waiting for data on port %d", uart_port);

    while (true) {
        int32_t len = uart_read_bytes(uart_port, buffer, sizeof(buffer), pdMS_TO_TICKS(50));
        last_read_result = len;  // Store last read result for status monitoring
        if (len < 0) {
            ESP_LOGE(TAG, "Error reading from UART port %d: %" PRId32, uart_port, len);
            vTaskDelay(pdMS_TO_TICKS(100));  // Delay before retry on error
        } else if (len == 0) {
            // No data received, log periodically (every 10 seconds) to confirm task is running
            uint32_t current_time = xTaskGetTickCount() * portTICK_PERIOD_MS;
            if (current_time - last_log_time > 10000) {
                ESP_LOGD(TAG, "UART task running, waiting for data (total received: %" PRIu32 " bytes)", total_bytes_received);
                last_log_time = current_time;
            }
            continue;
        }

        // Data received
        total_bytes_received += len;
        ESP_LOGD(TAG, "Received %" PRId32 " bytes from UART (total: %" PRIu32 " bytes)", len, total_bytes_received);

        stream_stats_increment(stream_stats, len, 0);

        esp_err_t err = esp_event_post(UART_EVENT_READ, len, &buffer, len, portMAX_DELAY);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to post UART read event: %s", esp_err_to_name(err));
        }
    }
}

void uart_inject(void *buf, size_t len) {
    esp_event_post(UART_EVENT_READ, len,  buf, len, portMAX_DELAY);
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

    esp_event_post(UART_EVENT_WRITE, len, buf, len, portMAX_DELAY);

    return written;
}

bool uart_get_gnss_status(uart_gnss_status_t *status) {
    if (status == NULL) {
        return false;
    }
    
    // Initialize status structure
    memset(status, 0, sizeof(uart_gnss_status_t));
    
    // Check if UART is initialized
    status->initialized = (uart_port >= 0);
    if (!status->initialized) {
        return true; // Return true even if not initialized, status reflects this
    }
    
    status->port = uart_port;
    
    // Get buffered data length
    esp_err_t err = uart_get_buffered_data_len(uart_port, (size_t *)&status->buffered_data_len);
    if (err != ESP_OK) {
        status->buffered_data_len = -1;
    }
    
    // Get stream statistics
    if (stream_stats != NULL) {
        stream_stats_values_t values;
        stream_stats_values(stream_stats, &values);
        status->total_bytes_in = values.total_in;
        status->total_bytes_out = values.total_out;
        status->rate_in = values.rate_in;
        status->rate_out = values.rate_out;
    }
    
    // Consider UART connected if we're receiving data (rate_in > 0 or buffered_data_len > 0)
    // or if we've received data recently (total_bytes_in > 0)
    status->connected = (status->rate_in > 0) || 
                        (status->buffered_data_len > 0) || 
                        (status->total_bytes_in > 0);
    
    // Store last read result
    status->last_read_result = last_read_result;
    
    return true;
}
