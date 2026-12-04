#!/bin/bash
# OLED render harness (3.7.43): builds render_main.cpp on the host with the
# REAL Adafruit GFX + QRCode + common_oled_util sources from .pio/libdeps
# (shim/ stands in for the Arduino core and the SH1106 driver) and renders
# the activation screen views + (3.7.52) the UTF-8 tale-title screens
# (3.7.54: + Hebrew, right-to-left; 3.7.56: + Arabic, shaped, tall rows,
# + the Russian check) to PNG.
#
#   firmware/scripts/oled_render/render.sh [outdir]     (default: ./out)
#
# Needs one esp32dev build (or a copied .pio/libdeps/esp32dev) for the libs.
# OLED_UTIL_DIR=<path> renders against a local oled-util checkout instead.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
HW="$(cd "$HERE/../.." && pwd)"
LIBS="$HW/.pio/libdeps/esp32dev"
OLED="${OLED_UTIL_DIR:-$LIBS/exmachina-common-oled-util}"
GFX="$LIBS/Adafruit GFX Library"
QR="$LIBS/QRCode/src"
OUT="${1:-$HERE/out}"
mkdir -p "$OUT"
for d in "$OLED" "$GFX" "$QR"; do [ -d "$d" ] || { echo "missing $d (run one esp32dev build first)"; exit 2; }; done

BIN="$OUT/oled_render"
# 3.7.52: oled-util v1.6.0+ has the pure UTF-8 helpers in oled_text.cpp
OLED_TEXT=""; [ -f "$OLED/oled_text.cpp" ] && OLED_TEXT="$OLED/oled_text.cpp"
# 3.7.54: oled-util v1.7.0+ has the bidi in oled_bidi.cpp
[ -f "$OLED/oled_bidi.cpp" ] && OLED_TEXT="$OLED_TEXT $OLED/oled_bidi.cpp"
# 3.7.56: oled-util v1.8.0+ has the Arabic shaper in oled_arabic.cpp
[ -f "$OLED/oled_arabic.cpp" ] && OLED_TEXT="$OLED_TEXT $OLED/oled_arabic.cpp"
cc -O1 -w -c "$QR/qrcode.c" -o "$OUT/qrcode.o"
c++ -std=c++17 -O1 -w -DARDUINO=100 -DOLED_RENDER_HARNESS \
  -I"$HERE/shim" -I"$GFX" -I"$QR" -I"$OLED" -I"$HW/include" \
  "$HERE/render_main.cpp" "$HERE/render_titles.cpp" "$HW/src/title_text.cpp" "$HW/src/activation_screen.cpp" "$HW/src/wifi_setup_screen.cpp" "$HW/src/guide_screen.cpp" \
  "$OLED/common_oled_util.cpp" "$OLED/oled_logic.cpp" $OLED_TEXT "$GFX/Adafruit_GFX.cpp" \
  "$OUT/qrcode.o" -o "$BIN"

"$BIN" "$OUT"
for f in "$OUT"/*.pbm; do
  python3 "$HERE/pbm2png.py" "$f" "${f%.pbm}.png" 4
done
ls -1 "$OUT"/*.png
