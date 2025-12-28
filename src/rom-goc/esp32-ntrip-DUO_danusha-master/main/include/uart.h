#ifndef ESP32_XBEE_UART_H
#define ESP32_XBEE_UART_H

#include <esp_event.h>
#include <stdbool.h>
#include <stdint.h>

ESP_EVENT_DECLARE_BASE(UART_EVENT_READ);
ESP_EVENT_DECLARE_BASE(UART_EVENT_WRITE);

#define UART_BUFFER_SIZE 4096

/**
 * @brief UART/GNSS status information
 */
typedef struct {
    bool initialized;          ///< UART driver is initialized
    bool connected;            ///< UART connection is active (receiving data)
    int port;                  ///< UART port number
    int32_t buffered_data_len; ///< Number of bytes in RX buffer
    uint32_t total_bytes_in;   ///< Total bytes received
    uint32_t total_bytes_out;  ///< Total bytes sent
    uint32_t rate_in;         ///< Current receive rate (bytes/s)
    uint32_t rate_out;        ///< Current send rate (bytes/s)
    int32_t last_read_result; ///< Last read operation result (<0 = error)
} uart_gnss_status_t;

void uart_init();

void uart_inject(void *data, size_t len);
int uart_log(char *buffer, size_t len);
int uart_nmea(const char *fmt, ...);
int uart_write(char *buffer, size_t len);

void uart_register_read_handler(esp_event_handler_t event_handler);
void uart_register_write_handler(esp_event_handler_t event_handler);

/**
 * @brief Get UART/GNSS connection status
 * @param status Pointer to status structure to fill
 * @return true if status was retrieved successfully, false otherwise
 */
bool uart_get_gnss_status(uart_gnss_status_t *status);

#endif //ESP32_XBEE_UART_H
