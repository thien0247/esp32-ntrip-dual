Dựa trên cấu hình dự án của bạn cho chip ESP32-S3, đây là lệnh `esptool.py merge_bin` tương ứng để gộp các file binary thành một file duy nhất.

Bạn có thể chạy lệnh này từ thư mục gốc của dự án sau khi đã biên dịch thành công.

```sh
esptool.py --chip esp32s3 merge_bin -o merged-flash.bin --flash_mode dio --flash_freq 80m --flash_size 16MB 0x0 build/bootloader/bootloader.bin 0x8000 build/partition_table/partition-table.bin 0x20000 build/esp32s3-ntrip-duo.bin
```

**Giải thích các thành phần trong lệnh:**

*   `--chip esp32s3`: Chỉ định loại chip là ESP32-S3.
*   `-o merged-flash.bin`: Tên file binary output sau khi gộp.
*   `--flash_mode dio`: Chế độ flash, được lấy từ cấu hình dự án của bạn.
*   `--flash_freq 80m`: Tần số flash. Tôi đã chọn 80m vì dự án của bạn có cấu hình cho PSRAM tốc độ cao.
*   `--flash_size 16MB`: Tổng dung lượng flash, khớp với cấu hình `menuconfig` bạn đã thiết lập.
*   `0x0 build/bootloader/bootloader.bin`: Nạp file bootloader vào địa chỉ `0x0`. (Lưu ý: ESP32-S3 nạp bootloader ở địa chỉ `0x0`, khác với ESP32 là `0x1000`).
*   `0x8000 build/partition_table/partition-table.bin`: Nạp bảng phân vùng vào địa chỉ `0x8000`.
*   `0x20000 build/esp32s3-ntrip-duo.bin`: Nạp file ứng dụng chính vào địa chỉ `0x20000`. Đây là địa chỉ của phân vùng `ota_0`. Tên file `esp32s3-ntrip-duo.bin` được lấy từ tên dự án của bạn cho target ESP32-S3.

Sau khi chạy lệnh này, bạn sẽ có file `merged-flash.bin` sẵn sàng để nạp vào toàn bộ chip flash bằng lệnh `esptool.py write_flash`.