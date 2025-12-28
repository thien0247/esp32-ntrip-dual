@echo off
REM Recovery script for ESP32 - Erase and reflash everything
REM Use this when device is in boot loop or flash is corrupted
REM
REM Usage: recover_flash.bat [COM_PORT] [BAUD_RATE]
REM Example: recover_flash.bat COM3 115200

setlocal enabledelayedexpansion

REM Default values
set PORT=%1
if "%PORT%"=="" set PORT=COM3
set BAUD=%2
if "%BAUD%"=="" set BAUD=115200
set CHIP=esp32

echo ========================================
echo ESP32 Flash Recovery Script
echo ========================================
echo.
echo WARNING: This will ERASE ALL DATA on the device!
echo Port: %PORT%
echo Baud: %BAUD%
echo Chip: %CHIP%
echo.
echo Press Ctrl+C to cancel, or
pause

REM Check if build directory exists
if not exist "build" (
    echo Error: build directory not found. Please build the project first.
    echo Run: idf.py build
    exit /b 1
)

REM Check if esptool is available
python -m esptool --help >nul 2>&1
if errorlevel 1 (
    echo Error: esptool not found. Please install it first.
    echo Run: pip install esptool
    exit /b 1
)

REM Step 1: Erase flash completely
echo.
echo ========================================
echo Step 1: Erasing flash...
echo ========================================
python -m esptool --chip %CHIP% --port %PORT% --baud %BAUD% erase_flash

if errorlevel 1 (
    echo.
    echo Error: Failed to erase flash!
    echo Please check:
    echo   1. Device is connected to %PORT%
    echo   2. Device is in download mode (hold BOOT button while pressing RESET)
    echo   3. Drivers are installed correctly
    exit /b 1
)

echo Flash erased successfully!
echo.

REM Step 2: Flash bootloader
echo ========================================
echo Step 2: Flashing bootloader...
echo ========================================
if not exist "build\bootloader\bootloader.bin" (
    echo Error: bootloader.bin not found!
    echo Please build the project first: idf.py build
    exit /b 1
)

python -m esptool --chip %CHIP% --port %PORT% --baud %BAUD% ^
    --before default_reset --after hard_reset ^
    write_flash ^
    --flash_mode dio ^
    --flash_freq 40m ^
    --flash_size 4MB ^
    0x1000 build\bootloader\bootloader.bin

if errorlevel 1 (
    echo Error: Failed to flash bootloader!
    exit /b 1
)

echo Bootloader flashed successfully!
echo.

REM Step 3: Flash partition table
echo ========================================
echo Step 3: Flashing partition table...
echo ========================================
if not exist "build\partition_table\partition-table.bin" (
    echo Error: partition-table.bin not found!
    exit /b 1
)

python -m esptool --chip %CHIP% --port %PORT% --baud %BAUD% ^
    --before default_reset --after hard_reset ^
    write_flash ^
    --flash_mode dio ^
    --flash_freq 40m ^
    --flash_size 4MB ^
    0x8000 build\partition_table\partition-table.bin

if errorlevel 1 (
    echo Error: Failed to flash partition table!
    exit /b 1
)

echo Partition table flashed successfully!
echo.

REM Step 4: Flash firmware to ota_0
echo ========================================
echo Step 4: Flashing firmware to ota_0 partition...
echo ========================================
set FIRMWARE_BIN=
if exist "build\esp32-ntrip-duo.bin" (
    set FIRMWARE_BIN=build\esp32-ntrip-duo.bin
) else if exist "build\esp32s3-ntrip-duo.bin" (
    set FIRMWARE_BIN=build\esp32s3-ntrip-duo.bin
) else (
    echo Error: Firmware binary not found!
    echo Please build the project first: idf.py build
    exit /b 1
)

python -m esptool --chip %CHIP% --port %PORT% --baud %BAUD% ^
    --before default_reset --after hard_reset ^
    write_flash ^
    --flash_mode dio ^
    --flash_freq 40m ^
    --flash_size 4MB ^
    0x20000 "%FIRMWARE_BIN%"

if errorlevel 1 (
    echo Error: Failed to flash firmware!
    exit /b 1
)

echo Firmware flashed successfully!
echo.

REM Step 5: Initialize OTA data partition
echo ========================================
echo Step 5: Initializing OTA data partition...
echo ========================================
if exist "build\ota_data_initial.bin" (
    python -m esptool --chip %CHIP% --port %PORT% --baud %BAUD% ^
        --before default_reset --after hard_reset ^
        write_flash ^
        --flash_mode dio ^
        --flash_freq 40m ^
        --flash_size 4MB ^
        0x19000 build\ota_data_initial.bin
    
    if errorlevel 1 (
        echo Warning: Failed to flash OTA data, but continuing...
    ) else (
        echo OTA data partition initialized!
    )
) else (
    echo Warning: ota_data_initial.bin not found, skipping OTA data initialization.
    echo You may need to run: idf.py ota-data-factory
)
echo.

REM Step 6: Flash www partition (optional)
echo ========================================
echo Step 6: Flashing www partition (optional)...
echo ========================================
if exist "build\www.bin" (
    python -m esptool --chip %CHIP% --port %PORT% --baud %BAUD% ^
        --before default_reset --after hard_reset ^
        write_flash ^
        --flash_mode dio ^
        --flash_freq 40m ^
        --flash_size 4MB ^
        0x320000 build\www.bin
    
    if errorlevel 1 (
        echo Warning: Failed to flash www partition, but continuing...
    ) else (
        echo WWW partition flashed successfully!
    )
) else (
    echo WWW partition not found, skipping...
)
echo.

echo ========================================
echo Recovery completed successfully!
echo ========================================
echo.
echo The device should now boot normally.
echo If it still doesn't work, try:
echo   1. Hold BOOT button and press RESET to enter download mode
echo   2. Run this script again with a slower baud rate: recover_flash.bat %PORT% 115200
echo   3. Check hardware connections and flash chip
echo.

