# Lệnh Merge Binary cho ESP32 với OTA Partition Table (4MB Flash)

## Lệnh đúng (cho OTA partition table - ESP32 4MB)

```bash
esptool.py --chip esp32 merge_bin \
    -o combined_ESP32_4MB.bin \
    --flash_mode dio \
    --flash_size 4MB \
    0x1000 build/bootloader/bootloader.bin \
    0x8000 build/partition_table/partition-table.bin \
    0x20000 build/esp32-ntrip-duo.bin \
    0x320000 build/www.bin
```

## Thay đổi quan trọng

**Offset firmware đã thay đổi từ `0x10000` → `0x20000`**

- ❌ **Sai**: `0x10000` - Đây là offset cho factory partition
- ✅ **Đúng**: `0x20000` - Đây là offset cho `ota_0` partition

## Giải thích các offset (ESP32 4MB Flash)

| Offset | Partition | Kích thước | Mô tả |
|--------|-----------|------------|-------|
| `0x1000` | Bootloader | ~64KB | Bootloader |
| `0x8000` | Partition Table | 4KB | Bảng phân vùng |
| `0x20000` | ota_0 | 1536KB | Partition ứng dụng OTA đầu tiên |
| `0x1A0000` | ota_1 | 1536KB | Partition ứng dụng OTA thứ hai |
| `0x320000` | www | 768KB | Partition SPIFFS cho web interface |
| `0x3E0000` | coredump | 64KB | Core dump partition |

## Partition Table Layout (4MB = 0x400000)

```
0x0000     - Bootloader (0x1000)
0x1000     - NVS (64KB)
0x11000    - OTA Data (8KB)
0x13000    - PHY Init (4KB)
0x20000    - OTA_0 (1536KB) ← Firmware flash here
0x1A0000   - OTA_1 (1536KB)
0x320000   - WWW (768KB) ← SPIFFS flash here
0x3F0000   - Core Dump (64KB)
```

## Sử dụng script tự động

### Linux/Mac:
```bash
chmod +x flash_ota.sh
./flash_ota.sh /dev/ttyUSB0 460800
```

### Windows:
```cmd
flash_ota.bat COM3 460800
```

## Flash file đã merge

Sau khi tạo file `combined_ESP32_4MB.bin`, bạn có thể flash toàn bộ:

```bash
# Linux/Mac
esptool.py --chip esp32 --port /dev/ttyUSB0 --baud 460800 \
    --before default_reset --after hard_reset \
    write_flash 0x0 combined_ESP32_4MB.bin

# Windows
python -m esptool --chip esp32 --port COM3 --baud 460800 ^
    --before default_reset --after hard_reset ^
    write_flash 0x0 combined_ESP32_4MB.bin
```

## Lưu ý

1. **Sau khi flash lần đầu**, bạn cần set OTA data partition:
   ```bash
   idf.py ota-data-factory
   ```
   hoặc
   ```bash
   esptool.py --chip esp32 --port COM_PORT ota-data-factory
   ```

2. **Bootloader offset**: ESP32 bootloader thường ở `0x1000` (không phải 0x0000)

3. **Kiểm tra partition table**: Đảm bảo `partitions.csv` có đúng cấu trúc OTA:
   ```
   ota_0,    app,  ota_0,   ,        1536K,
   ota_1,    app,  ota_1,   ,        1536K,
   www,      data, spiffs,  ,        768K,
   ```

4. **Flash size**: Đảm bảo sử dụng `--flash_size 4MB` (không phải 16MB)

## So sánh với ESP32-S3 16MB

| Thông số | ESP32-S3 16MB | ESP32 4MB |
|----------|---------------|-----------|
| Chip | esp32s3 | esp32 |
| Flash size | 16MB | 4MB |
| Flash freq | 80MHz | 40MHz |
| ota_0 size | 5MB | 1536KB |
| www size | 4MB | 768KB |
| www offset | 0xA20000 | 0x320000 |

## Build và Flash

1. **Set target chip**:
   ```bash
   idf.py set-target esp32
   ```

2. **Build project**:
   ```bash
   idf.py build
   ```

3. **Flash firmware**:
   ```bash
   ./flash_ota.sh /dev/ttyUSB0
   ```
   hoặc
   ```bash
   idf.py flash
   ```
