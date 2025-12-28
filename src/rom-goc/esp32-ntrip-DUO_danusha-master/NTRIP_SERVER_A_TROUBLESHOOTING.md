# Phân tích vấn đề NTRIP Server A: 0B in / 1.6kB out (8B/s)

## Vấn đề

NTRIP Server A hiển thị:
- **0B in** (0 bytes/s)
- **1.6kB out** (8 bytes/s) - Rất thấp

## Nguyên nhân có thể

### 1. **Không có dữ liệu từ UART (Nguyên nhân chính)**

NTRIP Server A hoạt động như sau:
- **Chờ dữ liệu từ UART** trước khi kết nối đến NTRIP caster
- Nếu không có dữ liệu từ UART → Không kết nối → Không gửi dữ liệu

**Code logic:**
```c
// NTRIP server chờ dữ liệu từ UART
if ((xEventGroupGetBits(server_event_group) & DATA_READY_BIT) == 0) {
    ESP_LOGI(TAG, "Waiting for UART input to connect to caster");
    // Blocking wait for UART data
    xEventGroupWaitBits(server_event_group, DATA_READY_BIT, true, false, portMAX_DELAY);
}
```

### 2. **GNSS Module không gửi dữ liệu RTCM**

Kiểm tra:
- GNSS module (UM980) có đang gửi dữ liệu RTCM qua UART không?
- UART có được cấu hình đúng không?
- GNSS module có ở chế độ base station không?

### 3. **NTRIP Server không active**

Kiểm tra:
- NTRIP Server A có được bật trong config không?
- Có log `"Waiting for UART input to connect to caster"` không?

### 4. **Kết nối đến NTRIP Caster bị ngắt**

Nếu đã kết nối nhưng bị ngắt:
- Kiểm tra log: `"Disconnected from ..."`
- Kiểm tra network connectivity
- Kiểm tra NTRIP caster có hoạt động không

## Cách kiểm tra

### 1. Kiểm tra log Serial

Tìm các log sau:

**Nếu chờ dữ liệu UART:**
```
I (xxx) NTRIP_SERVER: Waiting for UART input to connect to caster
$PESP,NTRIP,SRV,WAITING
```

**Nếu đã kết nối:**
```
I (xxx) NTRIP_SERVER: Successfully connected to host:port/mountpoint
$PESP,NTRIP,SRV,CONNECTED,host:port,mountpoint
```

**Nếu bị ngắt:**
```
W (xxx) NTRIP_SERVER: Disconnected from host:port/mountpoint
$PESP,NTRIP,SRV,DISCONNECTED,host:port,mountpoint
```

### 2. Kiểm tra UART stats trong MQTT

Subscribe topic: `rtk/{device_type}/{mac}/status`

Kiểm tra object `uart`:
```json
{
  "uart": {
    "bytes_in": 0,      // ← Nếu = 0, không có dữ liệu từ UART
    "bytes_out": 0,
    "rate_in": 0,
    "rate_out": 0
  }
}
```

### 3. Kiểm tra NTRIP Server status

Kiểm tra log NMEA:
- `$PESP,NTRIP,SRV,WAITING` - Đang chờ dữ liệu UART
- `$PESP,NTRIP,SRV,CONNECTING,...` - Đang kết nối
- `$PESP,NTRIP,SRV,CONNECTED,...` - Đã kết nối
- `$PESP,NTRIP,SRV,DISCONNECTED,...` - Bị ngắt

## Giải pháp

### Giải pháp 1: Kiểm tra GNSS Module

1. **Kiểm tra UART connection:**
   - Đảm bảo UART được kết nối đúng
   - Kiểm tra baud rate (thường 115200 hoặc 460800)
   - Kiểm tra TX/RX pins

2. **Kiểm tra GNSS module:**
   - GNSS module có đang ở chế độ base station không?
   - GNSS module có đang gửi RTCM data không?
   - Kiểm tra bằng cách đọc trực tiếp từ UART

3. **Kiểm tra UART config:**
   - Vào web interface: http://192.168.4.1
   - Kiểm tra UART settings
   - Đảm bảo UART đang active

### Giải pháp 2: Kiểm tra NTRIP Server Config

1. **Kiểm tra NTRIP Server A có active:**
   ```json
   {
     "command": "ntrip_a_config",
     "active": true
   }
   ```

2. **Kiểm tra cấu hình:**
   - Host: Đúng địa chỉ NTRIP caster
   - Port: Thường 2101
   - Mountpoint: Đúng mountpoint (bắt đầu bằng `/`)
   - Username/Password: Đúng credentials

### Giải pháp 3: Kiểm tra Network

1. **Kiểm tra WiFi connection:**
   - WiFi có kết nối không?
   - Có IP address không?
   - Có thể ping đến NTRIP caster không?

2. **Kiểm tra NTRIP Caster:**
   - NTRIP caster có hoạt động không?
   - Có thể kết nối từ máy tính không?
   - Mountpoint có tồn tại không?

## Debug Steps

### Step 1: Kiểm tra UART có nhận dữ liệu

1. Subscribe MQTT topic: `rtk/{device_type}/{mac}/status`
2. Kiểm tra `uart.bytes_in`:
   - Nếu > 0: UART đang nhận dữ liệu ✅
   - Nếu = 0: UART không nhận dữ liệu ❌

### Step 2: Kiểm tra NTRIP Server status

1. Xem log serial
2. Tìm log NTRIP_SERVER:
   - `Waiting for UART input` → Chờ dữ liệu UART
   - `Connecting to ...` → Đang kết nối
   - `Successfully connected` → Đã kết nối ✅
   - `Disconnected` → Bị ngắt ❌

### Step 3: Kiểm tra cấu hình

1. Kiểm tra NTRIP Server A config qua MQTT hoặc web interface
2. Đảm bảo:
   - `active = true`
   - `host` không rỗng
   - `port` hợp lệ (1-65535)
   - `mountpoint` bắt đầu bằng `/`
   - `username` và `password` đúng

## Kết luận

**Nguyên nhân chính:** NTRIP Server A không nhận được dữ liệu từ UART (GNSS module), nên không kết nối đến NTRIP caster và không gửi dữ liệu.

**Giải pháp:** Kiểm tra và đảm bảo:
1. GNSS module đang gửi RTCM data qua UART
2. UART được cấu hình đúng
3. NTRIP Server A được bật (`active = true`)
4. Network connection ổn định

## Lưu ý về Stats

- **"in"** trong NTRIP Server context: Dữ liệu từ UART (không phải từ network)
- **"out"**: Dữ liệu gửi đến NTRIP caster qua network
- Nếu `in = 0` → Không có dữ liệu từ UART → NTRIP server không hoạt động

