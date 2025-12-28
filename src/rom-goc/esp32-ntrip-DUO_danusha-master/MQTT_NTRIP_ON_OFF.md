# Lệnh MQTT để Bật/Tắt NTRIP Server

## Topic

```
rtk/{device_type}/{mac}/cmd
```

Ví dụ:
- `rtk/base/d0cf131546d8/cmd`
- `rtk/rover/d0cf131546d8/cmd`

## Lệnh Bật/Tắt NTRIP A

### Bật NTRIP A

**Command**: `ntrip_a_on` hoặc `ntrip_a_enable`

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

### Tắt NTRIP A

**Command**: `ntrip_a_off` hoặc `ntrip_a_disable`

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

## Lệnh Bật/Tắt NTRIP B

### Bật NTRIP B

**Command**: `ntrip_b_on` hoặc `ntrip_b_enable`

**Payload**:
```json
{
  "command": "ntrip_b_on"
}
```

hoặc

```json
{
  "command": "ntrip_b_enable"
}
```

### Tắt NTRIP B

**Command**: `ntrip_b_off` hoặc `ntrip_b_disable`

**Payload**:
```json
{
  "command": "ntrip_b_off"
}
```

hoặc

```json
{
  "command": "ntrip_b_disable"
}
```

## Response

### Topic Response:

```
rtk/{device_type}/{mac}/response
```

### Response khi thành công:

**Bật NTRIP A:**
```json
{
  "status": "ok",
  "message": "NTRIP A enabled, restarting device"
}
```

**Tắt NTRIP A:**
```json
{
  "status": "ok",
  "message": "NTRIP A disabled, restarting device"
}
```

**Bật NTRIP B:**
```json
{
  "status": "ok",
  "message": "NTRIP B enabled, restarting device"
}
```

**Tắt NTRIP B:**
```json
{
  "status": "ok",
  "message": "NTRIP B disabled, restarting device"
}
```

## Lưu ý quan trọng

1. **Thiết bị sẽ tự động khởi động lại** sau khi bật/tắt NTRIP
2. Cấu hình NTRIP (host, port, mountpoint, username, password) sẽ được giữ nguyên, chỉ thay đổi trạng thái bật/tắt
3. Sau khi khởi động lại, trạng thái mới sẽ có hiệu lực

## Ví dụ sử dụng

### Sử dụng mosquitto_pub (Linux/Mac):

**Bật NTRIP A:**
```bash
mosquitto_pub -h mqtt.server.com -t "rtk/base/d0cf131546d8/cmd" -m '{
  "command": "ntrip_a_on"
}'
```

**Tắt NTRIP A:**
```bash
mosquitto_pub -h mqtt.server.com -t "rtk/base/d0cf131546d8/cmd" -m '{
  "command": "ntrip_a_off"
}'
```

**Bật NTRIP B:**
```bash
mosquitto_pub -h mqtt.server.com -t "rtk/base/d0cf131546d8/cmd" -m '{
  "command": "ntrip_b_on"
}'
```

**Tắt NTRIP B:**
```bash
mosquitto_pub -h mqtt.server.com -t "rtk/base/d0cf131546d8/cmd" -m '{
  "command": "ntrip_b_off"
}'
```

### Sử dụng MQTT.fx hoặc MQTT client khác:

1. Kết nối đến MQTT broker
2. Subscribe topic: `rtk/{device_type}/{mac}/response` để nhận response
3. Publish đến topic: `rtk/{device_type}/{mac}/cmd` với payload JSON như trên

## Tóm tắt các lệnh

| Lệnh | Mô tả |
|------|-------|
| `ntrip_a_on` hoặc `ntrip_a_enable` | Bật NTRIP Server A |
| `ntrip_a_off` hoặc `ntrip_a_disable` | Tắt NTRIP Server A |
| `ntrip_b_on` hoặc `ntrip_b_enable` | Bật NTRIP Server B |
| `ntrip_b_off` hoặc `ntrip_b_disable` | Tắt NTRIP Server B |

## Kết hợp với cấu hình

Bạn cũng có thể bật/tắt NTRIP khi cấu hình bằng cách thêm tham số `active`:

```json
{
  "command": "ntrip_a_config",
  "host": "ntrip.server.com",
  "port": 2101,
  "mountpoint": "/MOUNT",
  "username": "user",
  "password": "pass",
  "active": true
}
```

- `"active": true` → Bật NTRIP A
- `"active": false` → Tắt NTRIP A

