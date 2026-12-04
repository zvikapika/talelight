# Licences

TaleLight by Studio ExMachina (Zvika Markfeld). Two licences, both **non-commercial**: build one for your family, remix
it, share your remix under the same terms. Selling lights, kits or a hosted service needs a separate agreement with the
author.

| Path | Licence | Text |
|---|---|---|
| `3d/` (STL, STEP, DXF), `pcb/` (KiCad project, gerbers, BOM/CPL, schematic, renders), `docs/` and every `README.md` / Markdown document, the images in `docs/img/` | **Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International** (CC BY-NC-SA 4.0) | [LICENSES/CC-BY-NC-SA-4.0.txt](LICENSES/CC-BY-NC-SA-4.0.txt), https://creativecommons.org/licenses/by-nc-sa/4.0/ |
| `firmware/` (including the vendored `firmware/lib/exmachina-common-*` libraries), `test-firmware/`, `firebase/` (functions, web app, admin console, rules), `tools/` | **PolyForm Noncommercial License 1.0.0** | [LICENSES/PolyForm-Noncommercial-1.0.0.md](LICENSES/PolyForm-Noncommercial-1.0.0.md), https://polyformproject.org/licenses/noncommercial/1.0.0 |

Required Notice: Copyright (c) 2026 Zvika Markfeld / Studio ExMachina (https://github.com/zvikapika/talelight)

Attribution for CC BY-NC-SA: "TaleLight by Zvika Markfeld / Studio ExMachina, https://github.com/zvikapika/talelight".

## Third-party components

These are not covered by the licences above; each keeps its own licence.

### Firmware (downloaded by PlatformIO at build time, not stored in this repo)

| Component | Licence | Used for |
|---|---|---|
| Arduino core for ESP32 3.3.x (via pioarduino platform 55.03.311) | LGPL-2.1 | framework |
| ESP-IDF (inside the Arduino core), incl. mbedTLS and libsodium | Apache-2.0 (mbedTLS: Apache-2.0, libsodium: ISC) | TLS, Ed25519 device keys |
| ArduinoJson 6 (bblanchon) | MIT | JSON |
| WiFiManager (tzapu) | MIT | Wi-Fi setup portal |
| NeoPixelBus (Makuna) | LGPL-3.0 | LED strip |
| Adafruit GFX Library, Adafruit SH110X | BSD | OLED drawing |
| Adafruit BusIO | MIT | I2C |
| QRCode (ricmoo) | MIT | QR code on the screen |
| ESP8266Audio (earlephilhower) 2.0.0 | **GPL-3.0** | MP3 decoding, with the bundled Helix MP3 decoder (RealNetworks **RPSL 1.0 / RCSL 1.0**) |

**Note on firmware binaries.** A firmware image built from `firmware/` links ESP8266Audio (GPL-3.0) and the Helix decoder
(RPSL/RCSL). If you **distribute** such a binary, the terms of those licences apply to that distribution as well. This
repo ships no TaleLight firmware binaries; you build your own. (The test firmware links only Adafruit GFX / BusIO /
SH110X and NeoPixelBus, and its prebuilt image is in the release.)

### Fonts in the firmware (bitmap fonts in `firmware/lib/exmachina-common-oled-util/fonts/`)

| Font | Licence |
|---|---|
| GNU FreeFont FreeSans / FreeSansBold, converted to 7 pt bitmaps (Latin, Latin Extended, Greek, Cyrillic, Hebrew) | GPL-3.0 with the GNU FreeFont font exception (embedding the font in a document or firmware does not make that work GPL) |
| Noto Sans Arabic Regular / Bold, converted to 7.5 pt bitmaps | SIL Open Font License 1.1 |
| Adafruit GFX built-in 5×7 / 6×8 font | BSD (Adafruit GFX) |

### Cloud Functions (`firebase/functions/package.json`, installed by `npm ci`)

| Package | Licence |
|---|---|
| firebase-admin | Apache-2.0 |
| firebase-functions | MIT |
| busboy | MIT |
| ffmpeg-static (downloads an FFmpeg binary that runs inside the upload function) | GPL-3.0-or-later (FFmpeg build: GPL) |
| ffprobe-static | MIT (the ffprobe binary: FFmpeg, GPL/LGPL) |

### Web app (`firebase/public/`)

| Component | Licence |
|---|---|
| SortableJS 1.15.6 (`sortable.min.js`) | MIT |
| Firebase JS SDK (served by Firebase Hosting at `/__/firebase/...`) | Apache-2.0 |
| Poppins (Google Fonts, loaded from fonts.googleapis.com) | SIL Open Font License 1.1 |
