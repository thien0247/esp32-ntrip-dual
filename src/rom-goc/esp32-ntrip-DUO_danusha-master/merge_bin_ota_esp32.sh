#!/bin/bash
# Merge binary script for ESP32 with OTA partition table (4MB flash) - Linux/Mac
# This script merges bootloader, partition table, firmware, and www into a single flashable binary

set -e

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

echo -e "${GREEN}========================================${NC}"
echo -e "${GREEN}ESP32 OTA Merge Binary Script (4MB)${NC}"
echo -e "${GREEN}========================================${NC}"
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

# Check for required files
MISSING_FILES=0

if [ ! -f "build/bootloader/bootloader.bin" ]; then
    echo -e "${RED}Error: build/bootloader/bootloader.bin not found${NC}"
    MISSING_FILES=1
fi

if [ ! -f "build/partition_table/partition-table.bin" ]; then
    echo -e "${RED}Error: build/partition_table/partition-table.bin not found${NC}"
    MISSING_FILES=1
fi

# Find firmware binary
FIRMWARE_BIN=""
if [ -f "build/esp32-ntrip-duo.bin" ]; then
    FIRMWARE_BIN="build/esp32-ntrip-duo.bin"
elif [ -f "build/esp32s3-ntrip-duo.bin" ]; then
    FIRMWARE_BIN="build/esp32s3-ntrip-duo.bin"
    echo -e "${YELLOW}Warning: Found ESP32-S3 binary, but this script is for ESP32${NC}"
else
    echo -e "${RED}Error: Firmware binary not found${NC}"
    echo "Expected: build/esp32-ntrip-duo.bin"
    MISSING_FILES=1
fi

if [ $MISSING_FILES -eq 1 ]; then
    echo ""
    echo "Please build the project first: idf.py build"
    exit 1
fi

echo -e "${GREEN}Found required files:${NC}"
echo "  - Bootloader: build/bootloader/bootloader.bin"
echo "  - Partition Table: build/partition_table/partition-table.bin"
echo "  - Firmware: $FIRMWARE_BIN"

HAS_WWW=0
if [ -f "build/www.bin" ]; then
    echo "  - WWW: build/www.bin"
    HAS_WWW=1
else
    echo "  - WWW: Not found (optional)"
fi
echo ""

# Output file name
OUTPUT_FILE="combined_ESP32_4MB.bin"

echo -e "${YELLOW}Merging binaries into $OUTPUT_FILE...${NC}"
echo ""

# Build merge command
MERGE_CMD="esptool.py --chip esp32 merge_bin -o $OUTPUT_FILE --flash_mode dio --flash_size 4MB 0x1000 build/bootloader/bootloader.bin 0x8000 build/partition_table/partition-table.bin 0x20000 \"$FIRMWARE_BIN\""

# Add www partition if it exists
if [ $HAS_WWW -eq 1 ]; then
    MERGE_CMD="$MERGE_CMD 0x320000 build/www.bin"
fi

# Execute merge command
echo -e "${YELLOW}Executing merge command...${NC}"
eval $MERGE_CMD

if [ $? -ne 0 ]; then
    echo ""
    echo -e "${RED}Error: Merge failed!${NC}"
    exit 1
fi

echo ""
echo -e "${GREEN}========================================${NC}"
echo -e "${GREEN}Merge completed successfully!${NC}"
echo -e "${GREEN}========================================${NC}"
echo ""

if [ -f "$OUTPUT_FILE" ]; then
    FILE_SIZE=$(stat -f%z "$OUTPUT_FILE" 2>/dev/null || stat -c%s "$OUTPUT_FILE" 2>/dev/null)
    SIZE_KB=$((FILE_SIZE / 1024))
    SIZE_MB=$((FILE_SIZE / 1048576))
    echo -e "${GREEN}Output file: $OUTPUT_FILE${NC}"
    echo "File size: $FILE_SIZE bytes ($SIZE_KB KB / $SIZE_MB MB)"
else
    echo -e "${RED}Warning: Output file not found!${NC}"
fi

echo ""
echo "You can now flash this file using:"
echo "  esptool.py --chip esp32 --port /dev/ttyUSB0 --baud 460800 \\"
echo "      --before default_reset --after hard_reset \\"
echo "      write_flash 0x0 $OUTPUT_FILE"
echo ""
echo "Or use the flash_ota.sh script:"
echo "  ./flash_ota.sh /dev/ttyUSB0"
echo ""

