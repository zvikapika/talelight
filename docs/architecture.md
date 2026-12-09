# How TaleLight works

The parts: the light (ESP32 firmware on the soundapp PCB), the Firebase backend, and the web app + admin console.
Setup of your own backend: [firebase-setup.md](firebase-setup.md). Security model: [security.md](security.md).

```mermaid
flowchart LR
  subgraph Light["TaleLight"]
    MCU["Lolin D32<br/>classic ESP32, 4 MB flash, 2 OTA slots"]
    DAC["PCM5102 I2S DAC module"] --> AMP["PAM8403 amp (on the PCB)"] --> SPK["speaker"]
    OLED["SH1106 128x64 OLED"]
    ENC["knob: rotary encoder + push"]
    TOUCH["TTP223 touch module<br/>under the top plateau"]
    LED["LED band, 16 WS2812-type pixels"]
    SD["microSD: tales + catalog"]
    BAT["one 18650 cell, USB-C charging"]
    MCU -- I2S --> DAC
    MCU --- OLED
    MCU --- ENC
    MCU --- TOUCH
    MCU -- GPIO13 --> LED
    MCU -- SPI --> SD
    BAT --> MCU
  end
  subgraph Firebase["your Firebase project"]
    HOST["Hosting<br/>&lt;project-id&gt;.web.app<br/>web app + admin console"]
    FN["Cloud Functions (2nd gen)<br/>39 HTTPS functions, us-central1"]
    RTDB[("Realtime Database<br/>deny-all client rules")]
    AUD[("audio bucket<br/>private, signed URLs")]
    FW[("firmware bucket<br/>public get, no listing")]
    AUTH["Firebase Auth<br/>Google sign-in"]
  end
  Family["family: phone / laptop"]
  Light -- "HTTPS /api/talelight/*<br/>Ed25519-signed" --> HOST
  HOST -- rewrites --> FN
  FN --> RTDB
  FN --> AUD
  FN --> FW
  Light -- "tale MP3 (signed URL)" --> AUD
  Light -- "OTA .bin" --> FW
  Family -- "Google ID token" --> HOST
  Family -- "tale upload (direct function URL)" --> FN
  Family --- AUTH
```

## The light

| Item | Fact | Source |
|---|---|---|
| Module | Wemos/Lolin D32, classic ESP32 (`board = esp32dev`), no PSRAM | `firmware/platformio.ini` |
| PCB | soundapp v4.2 ("AudioApp 4.2") up to v4.5 ("AudioApp 4.5"), hardware id `PCBV3` (the firmware store key; the board family name; the revision is the per-light Board revision setting below) | `pcb/soundapp-v4.2/` (the board of this build; v4.5, not used in this build, in `pcb/next/`), [FIRMWARE_MIGRATION_4.2_to_4.5.md](../pcb/next/soundapp-v4.5/FIRMWARE_MIGRATION_4.2_to_4.5.md), `firmware/include/constants.h` `HW_ID` |
| Audio | I2S (BCLK 17, LRC 4, DOUT 16) → PCM5102 DAC module → plug-in PAM8403 amp module → speaker. MP3 decoded on the ESP32 (Helix) | `constants.h` |
| Screen, knob | SH1106 128×64 I2C (SDA 21, SCL 14, 0x3C); encoder A/B on GPIO18/19, push on GPIO39 | `constants.h` |
| Touch | TTP223 module, OUT → GPIO34 (J10 pin 3), active HIGH, 30 ms debounce; the default touch input since FW 3.7.39. A capacitive pad on GPIO15 is the alternative (admin setting) | `firmware/include/digital_input.h`, `firebase/functions/touch_input.js` |
| LEDs | 13 WS2812-type pixels on GPIO13 (13 LEDs of a 60/m strip); night-light levels 1-3 | `constants.h` `LED_COUNT`, `LAMP_LEVELS` |
| SD card | SPI: MOSI 22, MISO 36, CLK 25, CS 23. Tales in `/messages/<trackId>.mp3`, catalog in `/messages/cat/` | `constants.h`, `firmware/include/catalog_store.h` |
| Power | one 18650 cell; GPIO27 (POWER_CTRL) switches the peripheral rail with a soft start; battery voltage on GPIO35 | `constants.h`, `firmware/include/rail_seq.h` |
| Flash layout | nvs, otadata, app0 + app1 (1.94 MB each, OTA), coredump | `firmware/partitions.csv` |

**Board revision (FW 3.7.63).** One per-light admin setting, `config.boardRev` = `le43` (default, "up to v4.3") /
`v44` / `v45`, carries every per-board difference. The firmware derives the amp compensation from it (13 dB amp gain +
7.3 dB digital on v4.4 and v4.5), and on v4.5 it turns on charge sense and forces the digital touch input (GPIO15 is the
USB sense there, so it can't be the capacitive pad). The light keeps it in NVS, so it applies from boot. Code:
`firmware/include/board_rev.h`, `firebase/functions/board_rev.js`; tests `test_board_rev`, `board_rev.test.js`.

**Charge state (FW 3.7.62, v4.5 only).** GPIO15 reads the D32's USB 5 V through a divider; the battery voltage is on
GPIO35 as on every board. A pure state machine (`firmware/include/charge_state.h`, `test_charge_state`) turns them into
on battery / charging / charged (charged = at least 4.15 V for 3 minutes without rising). The LEDs show it (playback and
the new-tales pulse come first), the light stays awake on USB instead of deep-sleeping, a plug-in wakes it, and signed
`deviceState` requests report `charge` + `vbat`, which the admin console shows (`firebase/functions/charge_sense.js`).
A boot self-test of the divider keeps it off on a board without one.

**Bus parking (FW 3.7.61).** Before every rail-off the firmware stops the I2C / SPI / I2S drivers and leaves every pin
that goes to a device on the switched rails undriven with no pull (the LED data line LOW), isolated in deep sleep; the
holds are released at the top of `setup()`. Without it the ESP32 pins powered the OLED, SD card and modules through
their input diodes while the rail was off (battery drain, odd starts). The I2C pull-ups on the always-on 3.3 V of
boards up to v4.4 still back-power the OLED; v4.5 moves them to the switched rail. Code: `firmware/include/bus_park.h`,
`test_bus_park`.

## Talking to the backend

All API calls go to `TL_API_BASE` = `https://<site>/api/talelight` (`firmware/include/user_config.h`), over validated
TLS, signed with the light's key ([security.md](security.md#device-authentication)).

| Call | When |
|---|---|
| `POST /syncPlayed` `{deviceId, played[], unplayed[], pinned[], unpinned[]}` | every sync, before `deviceState`, when the child played / pinned something |
| `GET /deviceState?deviceId=` | every sync: settings + the tale list with a signed URL per tale |
| `GET <signed URL>` | each tale the light doesn't have yet (Range resume; `GET /trackUrl` gets a fresh URL if one expired) |
| `GET /checkUpdate?deviceId=&version=&hwId=PCBV3` | interactive syncs only (hold the top 5 s, power-on) |
| `GET <firmware URL>` | when `checkUpdate` offers another version |
| `GET /activationState?deviceId=` | every 5 s while an unactivated light shows its activation screen |

## When the light syncs

| Trigger | Interactive (screen, colours, Wi-Fi setup if needed) | Firmware check |
|---|---|---|
| Hold the top for 5 s (`TOUCH_SYNC_HOLD_MS`) | yes | yes |
| Power-on / reset | yes | yes |
| Every hour, silently, in the dark (`HOURLY_SYNC_*`; skipped below 3.5 V) | no | no |
| Every night at 02:00 local time (`DAILY_SYNC_*`, `TL_TZ_INFO`) | no | no |

A purple pulse means new tales are waiting. Colours during an interactive sync: blue (connecting), green (online),
magenta (checking), purple scan (downloading tales), orange scan (downloading firmware).

## Over-the-air updates

```mermaid
sequenceDiagram
  participant You as You (build machine)
  participant G as firmware bucket
  participant R as Realtime Database
  participant L as Light
  You->>You: raise FW_VERSION, pio run
  You->>G: tools/publish_firmware.js uploads firmware/PCBV3/x_y_z.bin
  You->>R: tale-light/firmware/PCBV3/x_y_z = {version, url, sizeBytes, sha256}
  You->>R: activate (separate step): tale-light/config/activeFirmware/PCBV3 = x_y_z
  L->>R: checkUpdate (via the function) on an interactive sync
  R-->>L: active != running? {updateAvailable, version, url}
  L->>G: download (Range resume, MD5 check), write the other app slot, reboot
```

The server decides; "active ≠ running" means update, so activating an older version rolls back (the publisher asks
for `--allow-rollback` for that). Nothing is published when you build unless you set `TL_PUBLISH=1` / `TL_ACTIVATE=1`
(`firmware/publish_hook.py`); upload and activate are separate steps of `tools/publish_firmware.js`.

## Data model (Realtime Database)

```
tale-light/
  <deviceId>/
    config/        {name, brightnessPct, volumePct, oledTimeoutSec, sleepTimeoutSec, touchInput, ...}
    members/<uid>  {role: primary|secondary, name, addedAt}
    invites/<tok>  {createdBy, createdAt, expiresAt}          (7-day share links)
    tracks/<id>    {label, senderName, senderUid, sentAt, fileUrl (gs:// reference), durationSeconds,
                    wasPlayed, pinned, hidden, deleted, playOrder, ...}
    fwVersion, hwId, lastSeenAt                               (written by checkUpdate)
  device-owners/<deviceId> = <owner uid>
  users/<uid>/devices/<deviceId> {role, lastSentAt}
  firmware/PCBV3/<x_y_z>   {version, hwId, url, sizeBytes, sha256, uploadedAt}
  config/
    admins                = "a@example.com,b@example.com"   (optional; TL_ADMIN_EMAILS also counts)
    activeFirmware/PCBV3  = <x_y_z>
    deviceAuth            {mode: on|off, defaultNew: open|activation-required}
tale-light-auth/<deviceId>/   key, pending codes, verdict counters, events (device_auth.js)
tale-light-deleted/<deviceId> tombstone of a light the admin deleted
```

## Storage

```
gs://<project-id>-talelight-audio/<deviceId>/<trackId>.mp3   MP3 mono CBR 128 kb/s, 48 kHz, loudness-normalised (ffmpeg in talelightUpload)
gs://<project-id>-talelight-fw/firmware/PCBV3/<x_y_z>.bin     OTA images
```

## Web app and admin console

`firebase/public/index.html` is the family app: sign in with Google, **My Devices**, record or upload a tale, the tale
list (played / unplayed, pin, hide, rename, reorder, download, delete), **Sharing** (invite links), the owner's bedtime
settings (brightness, volume, screen timeout, lights-off timeout), activation. It reads the Firebase config of your
project from `/__/firebase/init.js` (served by Hosting) and calls `/api/talelight/*`; tale uploads go to the
`talelightUpload` function URL directly, because Hosting rewrites time out after 60 s and long recordings take longer
to convert.

`firebase/public/admin.html` is the admin console: lights, tales, members, device auth, firmware store.
