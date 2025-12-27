# ESP32 NTRIP DUO - ESP32-S3 Firmware

## Files Description
- `bootloader.bin` - ESP32 bootloader
- `partition-table.bin` - Partition table
- `esp32s3-ntrip-duo.bin` - Main application firmware
- `www.bin` - Web interface files
- `esp32s3-ntrip-duo.elf` - ELF file for debugging
- `esp32s3-ntrip-duo-merged.bin` - Complete firmware (all-in-one file)
- `download.conf` - Flash configuration for ESP32 Flash Download Tool

## Flash Instructions

### Using ESP32 Flash Download Tool
1. Download and install [ESP32 Flash Download Tool](https://www.espressif.com/en/support/download/other-tools)
2. Load the `download.conf` configuration
3. Set flash parameters: DIO mode, 8MB, 40MHz
4. Connect your ESP32-S3 and flash

### Using esptool.py (Individual Files)
```bash
pip install esptool

python -m esptool --chip esp32s3 -p COM_PORT -b 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_size 8MB --flash_freq 40m 0x1000 bootloader.bin 0x8000 partition-table.bin 0x10000 esp32s3-ntrip-duo.bin 0x210000 www.bin
```

### Using esptool.py (Merged Firmware - Recommended)
```bash
pip install esptool

python -m esptool --chip esp32s3 -p COM_PORT -b 460800 --before default_reset --after hard_reset write_flash 0x0 esp32s3-ntrip-duo-merged.bin
```

### Using ESP-IDF
```bash
idf.py -p COM_PORT flash
```

## Hardware Configuration

### ESP32-S3 Pin Mapping
**Status LEDs:**
- Red LED: GPIO 4
- Green LED: GPIO 5
- Blue LED: GPIO 6
- RSSI LED: GPIO 18
- Sleep LED: GPIO 21
- Assoc LED: GPIO 47

**UART (Default):**
- TX: GPIO 43
- RX: GPIO 44
- RTS: GPIO 16
- CTS: GPIO 15

**Button:** GPIO 0

## Features
- Dual NTRIP server support
- NTRIP client functionality  
- Serial Commands for GNSS configuration
- SD Card logging with daily RTCM rotation
- Web-based configuration interface
- WiFi AP and STA modes
- Bluetooth connectivity
- Status LED indicators

## First Time Setup
1. Flash the firmware
2. Connect to ESP32_NTRIP WiFi network (password: 12345678)
3. Open browser and navigate to http://192.168.4.1
4. Configure your WiFi and NTRIP settings
