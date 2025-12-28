@echo off
REM Merge binary files for ESP32-S3 with OTA partition table (Windows)
REM Creates a combined binary file ready for flashing

setlocal enabledelayedexpansion

set CHIP=esp32s3
set OUTPUT_FILE=combined_ESP32S3_16MB.bin

echo Merging binaries for ESP32-S3 with OTA partition table...
echo Output file: %OUTPUT_FILE%
echo.

REM Check if build directory exists
if not exist "build" (
    echo Error: build directory not found. Please build the project first.
    echo Run: idf.py build
    exit /b 1
)

REM Check if required files exist
if not exist "build\bootloader\bootloader.bin" (
    echo Error: bootloader.bin not found
    exit /b 1
)

if not exist "build\partition_table\partition-table.bin" (
    echo Error: partition-table.bin not found
    exit /b 1
)

REM Find firmware binary
set FIRMWARE_BIN=
if exist "build\esp32s3-ntrip-duo.bin" (
    set FIRMWARE_BIN=build\esp32s3-ntrip-duo.bin
) else if exist "build\esp32-ntrip-duo.bin" (
    set FIRMWARE_BIN=build\esp32-ntrip-duo.bin
) else (
    echo Error: Firmware binary not found
    exit /b 1
)

echo Using firmware: %FIRMWARE_BIN%
echo.

REM Merge binaries
REM Note: ota_0 partition starts at 0x20000 (not 0x10000 like factory)
python -m esptool --chip %CHIP% merge_bin ^
    -o %OUTPUT_FILE% ^
    --flash_mode dio ^
    --flash_size 16MB ^
    0x0000 build\bootloader\bootloader.bin ^
    0x8000 build\partition_table\partition-table.bin ^
    0x20000 "%FIRMWARE_BIN%" ^
    0xA20000 build\www.bin

if errorlevel 1 (
    echo.
    echo Error: Merge failed!
    exit /b 1
)

echo.
echo Success! Combined binary created: %OUTPUT_FILE%
echo.
echo To flash this file, use:
echo   esptool.py --chip esp32s3 --port COM_PORT write_flash 0x0 %OUTPUT_FILE%
echo.
echo Or flash individual files:
echo   esptool.py --chip esp32s3 --port COM_PORT --baud 460800 ^
echo     --before default_reset --after hard_reset ^
echo     write_flash --flash_mode dio --flash_freq 80m --flash_size 16MB ^
echo     0x1000 build\bootloader\bootloader.bin ^
echo     0x8000 build\partition_table\partition-table.bin ^
echo     0x20000 %FIRMWARE_BIN% ^
echo     0xA20000 build\www.bin

