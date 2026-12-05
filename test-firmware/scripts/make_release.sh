#!/usr/bin/env bash
# Build the test firmware and copy the flashable images to release/:
#   soundapp-hwtest-<ver>-factory.bin   merged image, flash at 0x0 (fresh boards: wipes NVS)
#   soundapp-hwtest-<ver>/              the four parts + flash-parts.sh (keeps NVS)
#   SHA256SUMS
# Usage: scripts/make_release.sh            (from soundapp/test-firmware/)
set -euo pipefail
cd "$(dirname "$0")/.."
VER=$(sed -n 's/.*-DHWTEST_VERSION=\\"\([^\\]*\)\\".*/\1/p' platformio.ini)
[ -n "$VER" ] || { echo "HWTEST_VERSION not found in platformio.ini" >&2; exit 1; }
B=.pio/build/esp32dev
# A cached build can skip the post-build merge step: force a fresh link.
rm -f "$B/firmware.bin" "$B/firmware.factory.bin" "$B/firmware.elf"
${PIO:-pio} run -e esp32dev
BOOT_APP0="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin"
OUT=release
P="$OUT/soundapp-hwtest-$VER"
mkdir -p "$P"
cp "$B/firmware.factory.bin" "$OUT/soundapp-hwtest-$VER-factory.bin"
cp "$B/bootloader.bin" "$B/partitions.bin" "$B/firmware.bin" "$P/"
cp "$BOOT_APP0" "$P/boot_app0.bin"
cat > "$P/flash-parts.sh" <<'EOF'
#!/usr/bin/env bash
# Flash the test firmware WITHOUT erasing NVS (Wi-Fi credentials, device keys).
# Usage: ./flash-parts.sh /dev/cu.usbserial-XXXX
set -euo pipefail
PORT=${1:?serial port, e.g. /dev/cu.usbserial-0001}
cd "$(dirname "$0")"
ESPTOOL=${ESPTOOL:-esptool.py}   # may hold args, e.g. "python -m esptool"
$ESPTOOL --chip esp32 --port "$PORT" --baud 460800 write_flash --flash_mode dio --flash_freq 40m --flash_size 4MB \
  0x1000 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
EOF
chmod +x "$P/flash-parts.sh"
( cd "$OUT" && shasum -a 256 "soundapp-hwtest-$VER-factory.bin" "soundapp-hwtest-$VER"/*.bin > "SHA256SUMS-$VER" )
echo "release $VER:"
ls -la "$OUT" "$P"
cat "$OUT/SHA256SUMS-$VER"
