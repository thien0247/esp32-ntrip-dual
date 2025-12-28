#!/bin/bash
# Merge binary files for ESP32-S3 with OTA partition table
# Creates a combined binary file ready for flashing

set -e

CHIP="esp32s3"
OUTPUT_FILE="combined_ESP32S3_16MB.bin"

echo "Merging binaries for ESP32-S3 with OTA partition table..."
echo "Output file: $OUTPUT_FILE"
echo ""

# Check if build directory exists
if [ ! -d "build" ]; then
    echo "Error: build directory not found. Please build the project first."
    echo "Run: idf.py build"
    exit 1
fi

# Check if required files exist
if [ ! -f "build/bootloader/bootloader.bin" ]; then
    echo "Error: bootloader.bin not found"
    exit 1
fi

if [ ! -f "build/partition_table/partition-table.bin" ]; then
    echo "Error: partition-table.bin not found"
    exit 1
fi

# Find firmware binary
FIRMWARE_BIN=""
if [ -f "build/esp32s3-ntrip-duo.bin" ]; then
    FIRMWARE_BIN="build/esp32s3-ntrip-duo.bin"
elif [ -f "build/esp32-ntrip-duo.bin" ]; then
    FIRMWARE_BIN="build/esp32-ntrip-duo.bin"
else
    echo "Error: Firmware binary not found"
    exit 1
fi

echo "Using firmware: $FIRMWARE_BIN"
echo ""

# Merge binaries
# Note: ota_0 partition starts at 0x20000 (not 0x10000 like factory)
esptool.py --chip $CHIP merge_bin \
    -o $OUTPUT_FILE \
    --flash_mode dio \
    --flash_size 16MB \
    0x0000 build/bootloader/bootloader.bin \
    0x8000 build/partition_table/partition-table.bin \
    0x20000 "$FIRMWARE_BIN" \
    0xA20000 build/www.bin

echo ""
echo "Success! Combined binary created: $OUTPUT_FILE"
echo ""
echo "To flash this file, use:"
echo "  esptool.py --chip esp32s3 --port COM_PORT write_flash 0x0 $OUTPUT_FILE"
echo ""
echo "Or flash individual files:"
echo "  esptool.py --chip esp32s3 --port COM_PORT --baud 460800 \\"
echo "    --before default_reset --after hard_reset \\"
echo "    write_flash --flash_mode dio --flash_freq 80m --flash_size 16MB \\"
echo "    0x1000 build/bootloader/bootloader.bin \\"
echo "    0x8000 build/partition_table/partition-table.bin \\"
echo "    0x20000 $FIRMWARE_BIN \\"
echo "    0xA20000 build/www.bin"

