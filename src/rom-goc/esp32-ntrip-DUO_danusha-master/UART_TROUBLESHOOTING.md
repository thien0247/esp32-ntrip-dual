# Hướng dẫn Troubleshooting UART - Không nhận được dữ liệu từ UM980

## Các vấn đề thường gặp và cách kiểm tra:

### 1. **Kiểm tra Baud Rate**
- **Mặc định**: 115200 bps
- **UM980 có thể dùng**: 9600, 38400, 115200, 460800, 921600
- **Cách kiểm tra**: Xem log khi boot, tìm dòng "UART initialized: port=X, baud=Y"
- **Cách thay đổi**: Qua web interface hoặc MQTT command

### 2. **Kiểm tra UART Port và Pins**
- **ESP32-S3 mặc định**:
  - UART Port: UART_NUM_0
  - TX Pin: GPIO43
  - RX Pin: GPIO44
  - RTS Pin: GPIO16
  - CTS Pin: GPIO15
- **Cách kiểm tra**: Xem log "UART initialized" để xác nhận pins
- **Lưu ý**: Đảm bảo UM980 được kết nối đúng pins

### 3. **Kiểm tra Flow Control**
- **Mặc định**: Disabled
- **Nếu UM980 yêu cầu**: Có thể cần bật RTS/CTS
- **Cách bật**: Qua web interface hoặc config

### 4. **Kiểm tra UART Task**
- **Log khi nhận dữ liệu**: "Received X bytes from UART"
- **Log khi không có dữ liệu**: "UART task running, waiting for data" (mỗi 10 giây)
- **Nếu không thấy log**: UART task có thể không chạy

### 5. **Kiểm tra kết nối vật lý**
- Đảm bảo UM980 được cấp nguồn
- Kiểm tra dây TX/RX có đảo ngược không (TX của ESP32 nối với RX của UM980)
- Kiểm tra GND chung
- Kiểm tra điện áp logic (3.3V cho ESP32-S3)

### 6. **Kiểm tra UM980 có đang gửi dữ liệu**
- Sử dụng logic analyzer hoặc oscilloscope
- Kiểm tra xem có tín hiệu trên RX pin không
- Kiểm tra baud rate thực tế

### 7. **Debug Commands qua MQTT**
```json
{
  "cmd": "set_name",
  "name": "test"
}
```
Gửi lệnh này để test UART write, nếu UM980 phản hồi thì UART write hoạt động.

### 8. **Kiểm tra Logs**
Sau khi thêm debug logs, bạn sẽ thấy:
- `I (XXX) UART: Initializing UART port X` - Khi init
- `I (XXX) UART: UART initialized: port=X, baud=Y, tx_pin=Z, rx_pin=W...` - Config
- `I (XXX) UART: UART task started, waiting for data on port X` - Task started
- `D (XXX) UART: Received X bytes from UART (total: Y bytes)` - Khi nhận dữ liệu
- `D (XXX) UART: UART task running, waiting for data (total received: X bytes)` - Mỗi 10s nếu không có dữ liệu

### 9. **Các bước kiểm tra nhanh**
1. Kiểm tra log "UART initialized" - xác nhận config đúng
2. Kiểm tra log "UART task started" - xác nhận task chạy
3. Kiểm tra log "Received X bytes" - xác nhận có dữ liệu
4. Nếu không thấy "Received", kiểm tra:
   - UM980 có đang gửi không?
   - Baud rate có đúng không?
   - Pins có đúng không?
   - Kết nối vật lý có tốt không?

### 10. **Cấu hình UM980 thường dùng**
- **Baud Rate**: 115200 hoặc 460800
- **Data Bits**: 8
- **Stop Bits**: 1
- **Parity**: None
- **Flow Control**: Thường không cần, nhưng có thể cần RTS/CTS

