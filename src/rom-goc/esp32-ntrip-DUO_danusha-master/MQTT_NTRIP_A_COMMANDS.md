# Lệnh MQTT để cấu hình NTRIP Server A

## Topic

```
rtk/{device_type}/{mac}/cmd
```

Ví dụ:
- `rtk/base/d0cf131546d8/cmd`
- `rtk/rover/d0cf131546d8/cmd`

Trong đó:
- `{device_type}`: `base` hoặc `rover`
- `{mac}`: MAC address của thiết bị (lowercase, không có dấu `:`)

## Lệnh cấu hình NTRIP A

### Command: `ntrip_a_config` hoặc `ntrip_a_set`

### Payload JSON:

```json
{
  "command": "ntrip_a_config",
  "host": "ntrip.server.com",
  "port": 2101,
  "mountpoint": "/MOUNT",
  "username": "username",
  "password": "password",
  "active": true
}
```

### Các tham số:

| Tham số | Kiểu | Bắt buộc | Mô tả |
|---------|------|----------|-------|
| `command` | string | ✅ | `"ntrip_a_config"` hoặc `"ntrip_a_set"` |
| `host` | string | ❌ | Địa chỉ host của NTRIP server |
| `port` | number | ❌ | Port của NTRIP server (thường là 2101) |
| `mountpoint` | string | ❌ | Mountpoint của NTRIP server (bắt đầu bằng `/`) |
| `username` | string | ❌ | Username để đăng nhập NTRIP server |
| `password` | string | ❌ | Password để đăng nhập NTRIP server |
| `active` | boolean | ❌ | `true` để bật NTRIP A, `false` để tắt |

**Lưu ý**: Ít nhất một tham số phải được cung cấp để lệnh có hiệu lực.

### Ví dụ sử dụng:

#### 1. Cấu hình đầy đủ NTRIP A:

```json
{
  "command": "ntrip_a_config",
  "host": "ntrip.gnss.io.vn",
  "port": 2101,
  "mountpoint": "/VRS-RTCM32",
  "username": "user123",
  "password": "pass123",
  "active": true
}
```

#### 2. Chỉ thay đổi host và port:

```json
{
  "command": "ntrip_a_config",
  "host": "new.ntrip.server.com",
  "port": 2101
}
```

#### 3. Chỉ bật/tắt NTRIP A:

```json
{
  "command": "ntrip_a_config",
  "active": true
}
```

#### 4. Chỉ thay đổi mountpoint:

```json
{
  "command": "ntrip_a_config",
  "mountpoint": "/NEW_MOUNTPOINT"
}
```

## Response

### Topic Response:

```
rtk/{device_type}/{mac}/response
```

### Response khi thành công:

```json
{
  "status": "ok",
  "message": "NTRIP A configured, restarting device"
}
```

### Response khi lỗi:

```json
{
  "status": "error",
  "message": "No valid NTRIP A configuration parameters provided"
}
```

## Lưu ý quan trọng

1. **Thiết bị sẽ tự động khởi động lại** sau khi cấu hình thành công
2. Chỉ các tham số được cung cấp mới được cập nhật, các tham số khác giữ nguyên
3. Ít nhất một tham số phải được cung cấp
4. Sau khi khởi động lại, cấu hình mới sẽ có hiệu lực

## Các lệnh khác liên quan NTRIP A

### Bật NTRIP A:

**Topic**: `rtk/{device_type}/{mac}/cmd`

**Payload**:
```json
{
  "command": "ntrip_a_on"
}
```
hoặc
```json
{
  "command": "ntrip_a_enable"
}
```

### Tắt NTRIP A:

**Topic**: `rtk/{device_type}/{mac}/cmd`

**Payload**:
```json
{
  "command": "ntrip_a_off"
}
```
hoặc
```json
{
  "command": "ntrip_a_disable"
}
```

## Ví dụ sử dụng với MQTT client

### Sử dụng mosquitto_pub (Linux/Mac):

```bash
mosquitto_pub -h mqtt.server.com -t "rtk/base/d0cf131546d8/cmd" -m '{
  "command": "ntrip_a_config",
  "host": "ntrip.gnss.io.vn",
  "port": 2101,
  "mountpoint": "/VRS-RTCM32",
  "username": "user123",
  "password": "pass123",
  "active": true
}'
```

### Sử dụng MQTT.fx hoặc MQTT client khác:

1. Kết nối đến MQTT broker
2. Subscribe topic: `rtk/{device_type}/{mac}/response` để nhận response
3. Publish đến topic: `rtk/{device_type}/{mac}/cmd` với payload JSON như trên

## Kiểm tra cấu hình hiện tại

Để xem cấu hình NTRIP A hiện tại, subscribe topic `info`:

**Topic**: `rtk/{device_type}/{mac}/info`

Response sẽ chứa thông tin về NTRIP server A trong object `ntrip_a` hoặc tương tự.

