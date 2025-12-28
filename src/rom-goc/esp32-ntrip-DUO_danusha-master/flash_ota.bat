@echo off
REM Flash script for ESP32 with OTA partition table (4MB flash) - Windows
REM This script flashes firmware to ota_0 partition (offset 0x20000)

setlocal enabledelayedexpansion

REM Default values
set PORT=%1
if "%PORT%"=="" set PORT=COM3
set BAUD=%2
if "%BAUD%"=="" set BAUD=460800
set CHIP=esp32

echo ESP32 OTA Flash Script (4MB Flash)
echo Port: %PORT%
echo Baud: %BAUD%
echo.

REM Check if build directory exists
if not exist "build" (
    echo Error: build directory not found. Please build the project first.
    echo Run: idf.py build
    exit /b 1
)

REM Find the firmware binary
set FIRMWARE_BIN=
if exist "build\esp32-ntrip-duo.bin" (
    set FIRMWARE_BIN=build\esp32-ntrip-duo.bin
) else if exist "build\esp32s3-ntrip-duo.bin" (
    set FIRMWARE_BIN=build\esp32s3-ntrip-duo.bin
) else (
    echo Warning: Firmware binary not found in build directory.
    echo Please build the project first: idf.py build
    exit /b 1
)

echo Found firmware: %FIRMWARE_BIN%
echo.

REM Flash command for OTA partition table
REM ota_0 starts at 0x20000 (not 0x10000 like factory partition)
echo Flashing firmware to ota_0 partition (0x20000)...
python -m esptool --chip %CHIP% ^
    --port %PORT% ^
    --baud %BAUD% ^
    --before default_reset ^
    --after hard_reset ^
    write_flash ^
    --flash_mode dio ^
    --flash_freq 40m ^
    --flash_size 4MB ^
    0x1000 build\bootloader\bootloader.bin ^
    0x8000 build\partition_table\partition-table.bin ^
    0x20000 "%FIRMWARE_BIN%"

if errorlevel 1 (
    echo.
    echo Error: Flash failed!
    exit /b 1
)

REM Check if www partition exists and flash it
REM www partition offset for 4MB: after ota_0 (1536K) + ota_1 (1536K) = 0x320000
if exist "build\www.bin" (
    echo.
    echo Flashing www partition (0x320000)...
    python -m esptool --chip %CHIP% ^
        --port %PORT% ^
        --baud %BAUD% ^
        --before default_reset ^
        --after hard_reset ^
        write_flash ^
        --flash_mode dio ^
        --flash_freq 40m ^
        --flash_size 4MB ^
        0x320000 build\www.bin
)

echo.
echo Flash completed successfully!
echo.
echo Note: After first flash, you may need to set OTA data partition.
echo You can do this by running: idf.py ota-data-factory
