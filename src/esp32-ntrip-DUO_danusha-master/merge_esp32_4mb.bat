@echo off
REM Merge binary files for ESP32-D0WD-V3 (4MB Flash)
REM Chip: ESP32-D0WD-V3 (revision v3.1)
REM Flash size: 4MB
REM Flash mode: dio

REM Set target to ESP32
idf.py set-target esp32

REM Build the project
idf.py build

REM Merge binaries using esptool
REM Note: Bootloader offset is 0x1000 for ESP32 (not 0x0000 like ESP32-S3)
esptool.py --chip esp32 merge_bin -o combined_ESP32_4MB.bin --flash_mode dio --flash_size 4MB 0x1000 build/bootloader/bootloader.bin 0x8000 build/partition_table/partition-table.bin 0x10000 build/esp32-ntrip-duo.bin 0x210000 build/www.bin

echo Combined binary created: combined_ESP32_4MB.bin
echo Flash size: 4MB
echo Chip: ESP32-D0WD-V3

