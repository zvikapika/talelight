#!/usr/bin/env bash
# Flash the test firmware WITHOUT erasing NVS (Wi-Fi credentials, device keys).
# Usage: ./flash-parts.sh /dev/cu.usbserial-XXXX
set -euo pipefail
PORT=${1:?serial port, e.g. /dev/cu.usbserial-0001}
cd "$(dirname "$0")"
ESPTOOL=${ESPTOOL:-esptool.py}   # may hold args, e.g. "python -m esptool"
$ESPTOOL --chip esp32 --port "$PORT" --baud 460800 write_flash --flash_mode dio --flash_freq 40m --flash_size 4MB \
  0x1000 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
