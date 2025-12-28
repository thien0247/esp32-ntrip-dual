
# MQTT Configuration

## MQTT Servers

- **Primary Server (pri):** `m.gnss.io.vn`
- **Secondary Server (slave):** `m.ntrip.io.vn`

## MQTT Topics

### Publish Topics

- **info**  
  Gửi thông tin thiết bị gồm:
    - `device_name`: Tên thiết bị
    - `device_id`: Mã thiết bị = {base/rover}device_mac
    - `device_mac`: Địa chỉ mac aabbccddee
    - `device_location`: Vị trí địa lý (tuỳ chọn)
    - `fw_ver`: Phiên bản firmware
    - `app_ver`: Phiên bản ứng dụng
    - ... (các trường bổ sung nếu cần)

- **status**  
  Báo cáo trạng thái tổng thể của thiết bị

- **uart_status**  
  Trạng thái kết nối, số liệu truyền nhận qua UART

### Subscribe Topics

- **cmd**  
  Nhận lệnh điều khiển từ server (thực thi điều khiển, cấu hình thiết bị, v.v.)

----

### Ví dụ cấu trúc chủ đề (topic):

- `rtk/{device_id}/info`
- `rtk/{device_id}status`
- `rtk/{device_id}uart_status`
- `rtk/{device_id}cmd`

> Trong đó `DEVICE_ID` được thay bằng mã thiết bị thực tế, đảm bảo định tuyến đúng trên hệ thống MQTT broker.
