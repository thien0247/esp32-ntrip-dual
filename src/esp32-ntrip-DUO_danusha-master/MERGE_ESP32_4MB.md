# Merge Binary cho ESP32-D0WD-V3 (4MB Flash)

## Thông tin Chip
- **Chip**: ESP32-D0WD-V3 (revision v3.1)
- **Flash Size**: 4MB
- **Flash Mode**: DIO
- **Features**: Wi-Fi, BT, Dual Core + LP Core, 240MHz

## Lệnh Merge

### Sử dụng esptool.py (Khuyến nghị)

```bash
# Set target về ESP32
idf.py set-target esp32

# Build project
idf.py build

# Merge binaries
esptool.py --chip esp32 merge_bin -o combined_ESP32_4MB.bin \
    --flash_mode dio \
    --flash_size 4MB \
    0x1000 build/bootloader/bootloader.bin \
    0x8000 build/partition_table/partition-table.bin \
    0x10000 build/esp32-ntrip-duo.bin \
    0x210000 build/www.bin
```

### Sử dụng Script

#### Linux/Mac:
```bash
chmod +x merge_esp32_4mb.sh
./merge_esp32_4mb.sh
```

#### Windows:
```cmd
merge_esp32_4mb.bat
```

## Partition Offsets

| Component | Offset | Size | Description |
|-----------|--------|------|-------------|
| Bootloader | 0x1000 | ~28KB | ESP32 bootloader |
| Partition Table | 0x8000 | 0x1000 | Partition table |
| Application | 0x10000 | 2MB | Main firmware |
| SPIFFS (www) | 0x210000 | 1MB | Web interface files |

## So sánh với ESP32-S3

| Item | ESP32-D0WD-V3 | ESP32-S3 |
|------|----------------|----------|
| Chip | esp32 | esp32s3 |
| Flash Size | 4MB | 16MB |
| Bootloader Offset | 0x1000 | 0x0000 |
| Partition Offset | 0x8000 | 0x8000 |
| App Offset | 0x10000 | 0x10000 |
| www Offset | 0x210000 | 0x210000 |

## Flash Firmware

Sau khi merge, flash firmware:

```bash
esptool.py --chip esp32 -p COM_PORT write_flash \
    --flash_mode dio \
    --flash_size 4MB \
    0x0 combined_ESP32_4MB.bin
```

Hoặc flash từng phần:

```bash
esptool.py --chip esp32 -p COM_PORT write_flash \
    --flash_mode dio \
    --flash_size 4MB \
    0x1000 build/bootloader/bootloader.bin \
    0x8000 build/partition_table/partition-table.bin \
    0x10000 build/esp32-ntrip-duo.bin \
    0x210000 build/www.bin
```

## Lưu ý

1. **Bootloader Offset**: ESP32-D0WD-V3 sử dụng offset 0x1000 (không phải 0x0000 như ESP32-S3)
2. **Flash Size**: Đảm bảo flash size là 4MB trong lệnh merge
3. **Partition Table**: Offset 0x210000 cho www partition vẫn đúng với 4MB flash
4. **Build Target**: Phải set target về `esp32` trước khi build

