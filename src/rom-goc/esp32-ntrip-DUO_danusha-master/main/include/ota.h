#ifndef ESP32_XBEE_OTA_H
#define ESP32_XBEE_OTA_H

#include <stdbool.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

/**
 * @brief Callback function type để gửi response/status qua MQTT hoặc interface khác
 * 
 * @param status Status string (e.g., "ok", "error", "progress")
 * @param message Message string
 */
typedef void (*ota_status_callback_t)(const char *status, const char *message);

/**
 * @brief Callback function type để gửi NMEA message qua UART
 * 
 * @param format Format string (printf-style)
 * @param ... Variable arguments
 */
typedef void (*ota_nmea_callback_t)(const char *format, ...);

/**
 * @brief Khởi tạo OTA module
 * 
 * @param status_cb Callback để gửi status messages
 * @param nmea_cb Callback để gửi NMEA messages
 */
void ota_init(ota_status_callback_t status_cb, ota_nmea_callback_t nmea_cb);

/**
 * @brief Bắt đầu quá trình cập nhật OTA
 * 
 * @param url URL của file firmware (phải là HTTPS)
 * @return true nếu bắt đầu thành công, false nếu đang có OTA đang chạy
 */
bool ota_start(const char *url);

/**
 * @brief Kiểm tra xem có OTA đang chạy không
 * 
 * @return true nếu OTA đang chạy, false nếu không
 */
bool ota_is_running(void);

/**
 * @brief Lấy task handle của OTA task (nếu đang chạy)
 * 
 * @return TaskHandle_t hoặc NULL
 */
TaskHandle_t ota_get_task_handle(void);

#endif //ESP32_XBEE_OTA_H

