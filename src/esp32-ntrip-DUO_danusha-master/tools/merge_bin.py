#!/usr/bin/env python3
"""
merge_bin.py - Simple binary merger for ESP32 firmware components

Usage:
  python tools/merge_bin.py --out combined.bin \
      --boot build/bootloader/bootloader.bin \
      --part build/partition_table/partition-table.bin \
      --app build/esp32-ntrip-duo.bin \
      --www build/www.bin

Default offsets (YD-ESP32-23 / typical ESP32):
  bootloader: 0x1000
  partition : 0x8000
  app       : 0x10000
  www (SPIFFS): 0x210000

The tool writes 0xFF for unused flash regions and verifies output size.
"""
import argparse
import os
import sys

DEFAULTS = {
    'boot_offset': 0x1000,
    'part_offset': 0x8000,
    'app_offset' : 0x10000,
    'www_offset' : 0x210000,
}


def read_file(path):
    if not os.path.isfile(path):
        print(f"Error: file not found: {path}")
        sys.exit(2)
    with open(path, 'rb') as f:
        return f.read()


def main():
    p = argparse.ArgumentParser(description='Merge ESP32 binary parts into single combined image')
    p.add_argument('--out', '-o', required=True, help='Output file (combined .bin)')
    p.add_argument('--boot', help='Bootloader binary', default='build/bootloader/bootloader.bin')
    p.add_argument('--part', help='Partition table binary', default='build/partition_table/partition-table.bin')
    p.add_argument('--app', help='Application binary', default='build/esp32-ntrip-duo.bin')
    p.add_argument('--www', help='SPIFFS/www binary (optional)', default='build/www.bin')
    p.add_argument('--boot-addr', type=lambda x: int(x,0), default=DEFAULTS['boot_offset'])
    p.add_argument('--part-addr', type=lambda x: int(x,0), default=DEFAULTS['part_offset'])
    p.add_argument('--app-addr',  type=lambda x: int(x,0), default=DEFAULTS['app_offset'])
    p.add_argument('--www-addr',  type=lambda x: int(x,0), default=DEFAULTS['www_offset'])
    p.add_argument('--flash-size', type=lambda x: int(x,0), default=0, help='Optional max flash size to enforce')

    args = p.parse_args()

    parts = []
    parts.append(('bootloader', args.boot, args.boot_addr))
    parts.append(('partition', args.part, args.part_addr))
    parts.append(('app', args.app, args.app_addr))

    include_www = os.path.isfile(args.www)
    if include_www:
        parts.append(('www', args.www, args.www_addr))
    else:
        print(f"Note: www binary not found at {args.www}; skipping SPIFFS")

    data_parts = []
    max_end = 0
    for name, path, addr in parts:
        data = read_file(path)
        end = addr + len(data)
        print(f"Found {name}: {path}, size={len(data):d} bytes, addr=0x{addr:x}")
        data_parts.append((addr, data))
        if end > max_end: max_end = end

    if args.flash_size:
        if max_end > args.flash_size:
            print(f"Error: combined image exceeds specified flash size {args.flash_size} bytes")
            sys.exit(3)

    # Create output buffer filled with 0xFF
    out = bytearray(b'\xFF') * max_end

    for addr, data in data_parts:
        out[addr:addr+len(data)] = data

    # Write file
    out_dir = os.path.dirname(args.out)
    if out_dir and not os.path.isdir(out_dir):
        os.makedirs(out_dir, exist_ok=True)

    with open(args.out, 'wb') as f:
        f.write(out)

    print(f"Written combined image: {args.out} (size={len(out)} bytes)")

if __name__ == '__main__':
    main()
