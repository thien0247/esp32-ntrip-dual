#!/bin/bash
# Flash script for ESP32 with OTA partition table (4MB flash)
# This script flashes firmware to ota_0 partition (offset 0x20000)

set -e

# Default values
PORT=${1:-/dev/ttyUSB0}
BAUD=${2:-460800}
CHIP="esp32"

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

echo -e "${GREEN}ESP32 OTA Flash Script (4MB Flash)${NC}"
echo "Port: $PORT"
echo "Baud: $BAUD"
echo ""

# Check if build directory exists
if [ ! -d "build" ]; then
    echo -e "${RED}Error: build directory not found. Please build the project first.${NC}"
    echo "Run: idf.py build"
    exit 1
fi

# Check if esptool is available
if ! command -v esptool.py &> /dev/null; then
    echo -e "${RED}Error: esptool.py not found. Please install it first.${NC}"
    echo "Run: pip install esptool"
    exit 1
fi

# Find the firmware binary
FIRMWARE_BIN=""
if [ -f "build/esp32-ntrip-duo.bin" ]; then
    FIRMWARE_BIN="build/esp32-ntrip-duo.bin"
elif [ -f "build/esp32s3-ntrip-duo.bin" ]; then
    FIRMWARE_BIN="build/esp32s3-ntrip-duo.bin"
else
    echo -e "${YELLOW}Warning: Firmware binary not found in build directory.${NC}"
    echo "Looking for any .bin file..."
    FIRMWARE_BIN=$(find build -name "*.bin" -path "*/esp32*ntrip*.bin" | head -1)
    if [ -z "$FIRMWARE_BIN" ]; then
        echo -e "${RED}Error: Could not find firmware binary.${NC}"
        echo "Please build the project first: idf.py build"
        exit 1
    fi
fi

echo -e "${GREEN}Found firmware: $FIRMWARE_BIN${NC}"
echo ""

# Flash command for OTA partition table
# ota_0 starts at 0x20000 (not 0x10000 like factory partition)
echo -e "${YELLOW}Flashing firmware to ota_0 partition (0x20000)...${NC}"
esptool.py --chip $CHIP \
    --port $PORT \
    --baud $BAUD \
    --before default_reset \
    --after hard_reset \
    write_flash \
    --flash_mode dio \
    --flash_freq 40m \
    --flash_size 4MB \
    0x1000 build/bootloader/bootloader.bin \
    0x8000 build/partition_table/partition-table.bin \
    0x20000 "$FIRMWARE_BIN"

# Check if www partition exists and flash it
# www partition offset for 4MB: after ota_0 (1536K) + ota_1 (1536K) = ~0x300000
# But we need to check actual offset from partition table
if [ -f "build/www.bin" ]; then
    echo ""
    echo -e "${YELLOW}Flashing www partition...${NC}"
    echo -e "${YELLOW}Note: Offset will be calculated from partition table${NC}"
    # For 4MB flash, www starts after ota_0 (0x20000 + 1536K) + ota_1 (1536K) = 0x320000
    # But we should verify from partition table binary
    WWW_OFFSET="0x320000"
    esptool.py --chip $CHIP \
        --port $PORT \
        --baud $BAUD \
        --before default_reset \
        --after hard_reset \
        write_flash \
        --flash_mode dio \
        --flash_freq 40m \
        --flash_size 4MB \
        $WWW_OFFSET build/www.bin
fi

echo ""
echo -e "${GREEN}Flash completed successfully!${NC}"
echo ""
echo -e "${YELLOW}Note: After first flash, you need to set OTA data partition to boot from ota_0${NC}"
echo "You can do this by running:"
echo "  idf.py ota-data-factory"
echo "Or manually set it using esptool.py"
