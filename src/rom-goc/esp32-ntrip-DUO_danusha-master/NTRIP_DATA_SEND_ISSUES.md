# Phân tích các vấn đề có thể khiến NTRIP không gửi dữ liệu lên caster

## Các vấn đề phát hiện:

### 1. **Race Condition với CASTER_READY_BIT** ⚠️ CRITICAL
**Vị trí:** `ntrip_server_uart_handler()` - dòng 88

**Vấn đề:**
- Nếu dữ liệu từ UART đến **trước khi** `CASTER_READY_BIT` được set (khoảng thời gian giữa khi kết nối thành công và set bit), dữ liệu sẽ bị **bỏ qua hoàn toàn**.
- Điều này có thể xảy ra khi:
  - Dữ liệu đến ngay sau khi kết nối thành công nhưng trước khi `xEventGroupSetBits(server_event_group, CASTER_READY_BIT)` được gọi
  - Có delay nhỏ giữa việc kết nối và set bit

**Code hiện tại:**
```c
// Игнорирование данных если кастер не готов к приёму
if ((event_bits & CASTER_READY_BIT) == 0) return;  // ← Dữ liệu bị bỏ qua!
```

### 2. **Mutex Timeout - Mất dữ liệu im lặng** ⚠️ HIGH
**Vị trí:** `ntrip_server_uart_handler()` - dòng 94

**Vấn đề:**
- Nếu `xSemaphoreTake(sock_mutex, pdMS_TO_TICKS(100))` timeout (100ms), dữ liệu sẽ **không được gửi** và **không có cảnh báo**.
- Điều này có thể xảy ra khi:
  - Read task đang giữ mutex quá lâu
  - Có nhiều dữ liệu đến cùng lúc
  - Task priority thấp hơn các task khác

**Code hiện tại:**
```c
if (xSemaphoreTake(sock_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    // Gửi dữ liệu
}  // ← Nếu timeout, dữ liệu bị mất im lặng!
```

### 3. **Partial Write không được xử lý** ⚠️ MEDIUM
**Vị trí:** `ntrip_server_uart_handler()` - dòng 97

**Vấn đề:**
- Nếu `write()` trả về số bytes **nhỏ hơn** `length` (partial write), code không xử lý để gửi phần còn lại.
- Điều này có thể xảy ra khi:
  - Socket buffer đầy
  - Network congestion
  - Socket bị đóng một phần

**Code hiện tại:**
```c
int sent = write(sock, buffer, length);
if (sent < 0) {
    // Xử lý lỗi
} else {
    // Cập nhật stats với sent bytes
    // ← Không kiểm tra nếu sent < length!
}
```

### 4. **Write() trả về 0 - Không có cảnh báo** ⚠️ MEDIUM
**Vị trí:** `ntrip_server_uart_handler()` - dòng 97

**Vấn đề:**
- Nếu `write()` trả về `0` (không gửi được gì nhưng không có lỗi), code vẫn tiếp tục và không có cảnh báo.
- Điều này có thể xảy ra khi:
  - Socket buffer đầy và non-blocking
  - Socket bị đóng một phần

**Code hiện tại:**
```c
int sent = write(sock, buffer, length);
if (sent < 0) {
    // Xử lý lỗi
} else {
    // ← Không kiểm tra nếu sent == 0!
}
```

### 5. **Socket bị đóng nhưng sock vẫn >= 0** ⚠️ LOW
**Vị trí:** `ntrip_server_uart_handler()` - dòng 95

**Vấn đề:**
- Nếu socket bị đóng bởi caster nhưng `sock` vẫn `>= 0` (chưa được set về -1), `write()` sẽ trả về lỗi, nhưng có thể có delay.
- Điều này có thể xảy ra khi:
  - Caster đóng kết nối đột ngột
  - Network timeout
  - Read task phát hiện lỗi nhưng chưa kịp set sock = -1

## Đề xuất sửa lỗi:

### 1. Thêm buffer queue cho dữ liệu đến trước khi CASTER_READY_BIT được set
- Lưu dữ liệu vào queue khi CASTER_READY_BIT chưa được set
- Gửi dữ liệu từ queue khi CASTER_READY_BIT được set

### 2. Thêm cảnh báo khi mutex timeout
- Log warning khi mutex timeout
- Có thể tăng timeout hoặc retry

### 3. Xử lý partial write
- Kiểm tra nếu `sent < length`, retry gửi phần còn lại
- Hoặc log warning và tiếp tục

### 4. Xử lý write() trả về 0
- Kiểm tra nếu `sent == 0`, log warning
- Có thể retry hoặc đợi một chút

### 5. Kiểm tra socket state trước khi write
- Thêm kiểm tra socket state
- Set sock = -1 ngay khi phát hiện lỗi

