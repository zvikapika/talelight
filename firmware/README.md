# TaleLight firmware (FW 3.7.63)

PlatformIO project for the light: Arduino core 3.3 on a classic ESP32 (Wemos/Lolin D32) via the pioarduino platform
55.03.311. It runs on the "AudioApp" soundapp board up to v4.4 and on **"AudioApp 4.5"** (soundapp v4.5). It is the
product firmware 3.7.63 with three changes for this public repo:

1. **Your backend:** the server address and time zone come from `include/user_config.h` (copy
   `include/user_config.h.example`; [docs/firebase-setup.md §9](../docs/firebase-setup.md#9-configure-the-firmware)).
2. **Publishing is opt-in:** a plain `pio run` / `-t upload` publishes nothing; the post-build hook
   [`publish_hook.py`](publish_hook.py) only prints `Not published (set TL_PUBLISH=1 to upload, TL_ACTIVATE=1 to also
   activate)`. `TL_PUBLISH=1` uploads the build to YOUR project's firmware store, `TL_ACTIVATE=1` also makes it the
   active version, both through [`tools/publish_firmware.js`](../tools/publish_firmware.js) (which you can also run by
   hand: `status | upload | activate`). See [docs/firebase-setup.md §12](../docs/firebase-setup.md#12-publish-firmware-updates-to-your-lights-ota).
3. **No remote debug log:** the product sent touch/sync diagnostics to a private log service; that client is compiled
   out (`TL_REMOTE_LOG 0`). The records are still counted in RTC memory and dropped at each sync.

Licence: [PolyForm Noncommercial 1.0.0](../LICENSES/PolyForm-Noncommercial-1.0.0.md) (third-party libraries: their own
licences, see [LICENSES.md](../LICENSES.md)).

## Build, flash, test

```sh
cp include/user_config.h.example include/user_config.h   # set TL_SITE_HOST and TL_TZ_INFO
pio run -e esp32dev                  # build
pio run -e esp32dev -t upload        # flash over USB (CH340, 460800 baud)
pio device monitor                   # serial log at 115200
pio test -e native                   # 476 host unit tests, no hardware needed
python3 scripts/test_fw_publish_policy.py    # the publish hook's decision logic
```

Publish over the air (your project only; the project id comes from `TL_SITE_HOST` when it is `<id>.web.app` or
`<id>.firebaseapp.com`, else set `TL_PROJECT=<id>`):

```sh
TL_PUBLISH=1 pio run -e esp32dev                       # build + upload to the store, not activated
TL_ACTIVATE=1 pio run -e esp32dev                      # build + upload (if needed) + activate for all your lights
TL_ACTIVATE=1 TL_ALLOW_ROLLBACK=1 pio run -e esp32dev  # activating an OLDER version than the active one
TL_PUBLISH_DRYRUN=1 TL_PUBLISH=1 pio run -e esp32dev   # print the planned commands, run nothing
```

The build fails on purpose if `user_config.h` is missing or still has the placeholder host.

## Layout

| Path | What |
|---|---|
| `src/main.cpp` | setup/loop, sync, OTA check, screens, sleep/wake |
| `src/*.cpp`, `include/*.h` | one module per concern: touch (`touch_*`, `digital_input`), SD catalog (`catalog_*`), device auth (`device_auth`, `auth_canon`), activation (`activation_*`), daily/hourly schedule (`daily_schedule`, `silent_sync`), Game of Life playback screen (`life_sim`), LEDs (`led_util`, `lamp_color`, `pulse_timing`), rail sequencing (`rail_seq`), download resume (`dl_resume`) ... |
| `include/constants.h` | pins, timings, thresholds (every value has a comment saying why) |
| `include/user_config.h.example` | your backend + time zone |
| `lib/exmachina-common-*` | the shared helper libraries of the Studio ExMachina products, vendored at the versions this firmware pins: util, debug, connect (Wi-Fi + setup portal), audio (I2S + Helix MP3 task), oled (SH1106 UI, UTF-8 / Hebrew / Arabic text), ota, battery, led |
| `test/` | Unity tests for the pure modules (`pio test -e native`) |
| `certs/`, `scripts/gen_ca_bundle.py` | the TLS root store compiled into `include/ca_bundle.h` (Google Trust Services roots + GlobalSign R1) |
| `scripts/gen_auth_vectors.js` | regenerates `test/test_auth/vectors.h` from the server's `device_auth.js` |
| `scripts/oled_render/` | renders the real OLED screens to PNG on your computer (`render.sh`) |
| `partitions.csv` | 2 OTA app slots of 1.94 MB + NVS + coredump |
| `publish_hook.py`, `scripts/fw_publish_policy.py` | the opt-in OTA publish step after an esp32dev build (never for `native`) |

## Things to know

- **`FW_VERSION`** (`include/constants.h`) is what the light reports and the key of the OTA store. Raise it before
  every build you publish.
- **`HW_ID "PCBV3"`** is part of the OTA contract between the firmware and the functions: leave it.
- **Board revision** (FW 3.7.63, admin console → the light → **Board revision**: `up to v4.3` / `v4.4` / `v4.5`;
  default `up to v4.3`): the one hardware setting. `v4.4` compensates the board's lower amp gain; `v4.5` ("AudioApp 4.5")
  adds the same 13 dB amp compensation, turns on charge sense (USB on GPIO15: charging light, awake on USB) and forces
  the digital touch input. **On the AudioApp 4.2 board of this build, leave it at `up to v4.3`.** (`v4.5` is only for an AudioApp 4.5 board, a
  later revision not used in this build.) Board-level details:
  [pcb/next/soundapp-v4.5/FIRMWARE_MIGRATION_4.2_to_4.5.md](../pcb/next/soundapp-v4.5/FIRMWARE_MIGRATION_4.2_to_4.5.md).
- **Touch input:** the TTP223 module on GPIO34 (active HIGH) is the default. A capacitive pad on GPIO15 is supported too
  on boards up to v4.4 (admin console → the light → touch input).
- **Diagnostic builds:** `TOUCH_COLLECT_MODE=1 pio run ...` / `TOUCH_LIVE_MODE=1` (see `select_touch_collect_mode.py`)
  build touch-measurement firmware; flash those over USB only.
- **Hourly sync** costs battery: below 3.5 V it is skipped and only the 02:00 sync runs.
