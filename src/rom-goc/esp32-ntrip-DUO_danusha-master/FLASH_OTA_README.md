# Hướng dẫn Flash Firmware với OTA Partition Table

## Vấn đề

Khi sử dụng partition table với OTA (`ota_0` và `ota_1`), firmware phải được flash vào **offset `0x20000`** (partition `ota_0`) thay vì offset mặc định `0x10000` (factory partition).

## Giải pháp

### Cách 1: Sử dụng script tự động (Khuyến nghị)

#### Linux/Mac:
```bash
chmod +x flash_ota.sh
./flash_ota.sh [PORT] [BAUD]
# Ví dụ:
./flash_ota.sh /dev/ttyUSB0 460800
```

#### Windows:
```cmd
flash_ota.bat [PORT] [BAUD]
REM Ví dụ:
flash_ota.bat COM3 460800
```

### Cách 2: Flash thủ công bằng esptool

```bash
# Linux/Mac
esptool.py --chip esp32s3 \
    --port /dev/ttyUSB0 \
    --baud 460800 \
    --before default_reset \
    --after hard_reset \
    write_flash \
    --flash_mode dio \
    --flash_freq 80m \
    --flash_size 16MB \
    0x1000 build/bootloader/bootloader.bin \
    0x8000 build/partition_table/partition-table.bin \
    0x20000 build/esp32s3-ntrip-duo.bin \
    0xA20000 build/www.bin

# Windows
python -m esptool --chip esp32s3 ^
    --port COM3 ^
    --baud 460800 ^
    --before default_reset ^
    --after hard_reset ^
    write_flash ^
    --flash_mode dio ^
    --flash_freq 80m ^
    --flash_size 16MB ^
    0x1000 build\bootloader\bootloader.bin ^
    0x8000 build\partition_table\partition-table.bin ^
    0x20000 build\esp32s3-ntrip-duo.bin ^
    0xA20000 build\www.bin
```

### Cách 3: Sử dụng idf.py (Sau khi flash lần đầu)

Sau khi đã flash firmware vào `ota_0` lần đầu, bạn có thể sử dụng:

```bash
# Set OTA data để boot từ ota_0
idf.py ota-data-factory

# Hoặc flash trực tiếp vào ota_0
idf.py flash
```

**Lưu ý**: `idf.py flash` sẽ tự động detect partition và flash vào đúng vị trí.

## Sau khi flash lần đầu

Sau khi flash firmware vào `ota_0` lần đầu, bạn cần set OTA data partition để ESP32 biết boot từ partition nào:

```bash
idf.py ota-data-factory
```

Hoặc sử dụng esptool:

```bash
esptool.py --chip esp32s3 --port /dev/ttyUSB0 ota-data-factory
```

## Kiểm tra

Sau khi flash, kiểm tra log boot để đảm bảo:
- Partition table được đọc đúng
- `ota_0` partition có valid magic byte
- Boot thành công từ `ota_0`

## Troubleshooting

### Lỗi: "ota data partition invalid"
- Chạy: `idf.py ota-data-factory` để set OTA data partition

### Lỗi: "invalid magic byte"
- Đảm bảo flash vào đúng offset `0x20000` (không phải `0x10000`)
- Kiểm tra firmware binary có tồn tại không

### Lỗi: "No bootable app partitions"
- Đảm bảo đã flash firmware vào `ota_0` partition
- Kiểm tra partition table có đúng không

