# TaleLight: a night light that plays bedtime stories from the people who love you

<img src="docs/img/talelight-render.webp" alt="TaleLight: a translucent seven-lobed shell glowing warm white on a speckled base with a small screen and a knob" width="420" align="right">

A parent, a grandparent or an aunt far away records a bedtime tale on their phone. A few minutes later the child's
night light glows with a slow purple pulse: a new story is waiting. The child turns the knob to pick it and presses to
play it, in that person's own voice, while the light fills the room with gently changing colours.

TaleLight is an ESP32 night light with a speaker, a small OLED screen, a knob and a touch pad, in a 3D-printed
translucent shell. Behind it is a small web app on **your own** Google Firebase project (Blaze plan, typically $0 a
month for a family). It is made by
Studio ExMachina, whose products are about one thing: a closer, more meaningful connection between children and the
people who love them.

**What it does**

- **Tales from the family:** record or upload in the web app (phone or computer, nothing to install); invite
  grandparents and others with a link.
- **Plays them by the bed:** turn the knob to choose, press to play, turn while playing for the volume; pinned and new
  tales first. Titles in Latin, Greek, Cyrillic, Hebrew and Arabic scripts.
- **A real night light:** tap the top plateau for three warm levels; the light fades off by itself.
- **Quiet syncing:** every hour, in the dark and without a sound, plus once at 02:00. Hold the top for 5 seconds to
  fetch new tales right away.
- **A calm screen:** while a tale plays, Conway's Game of Life drifts slowly across the OLED.
- **Private by design:** the family's recordings sit in a private bucket of your own project, reachable only by your
  light (Ed25519-signed requests, activated with a code on its screen) and by the family members you invite.
- **Battery powered:** one 18650 cell, USB-C charging, deep sleep between uses; firmware updates over the air from your
  own project.

<br clear="right">

## Build one

| Step | Where |
|---|---|
| 1. Order the PCB (JLCPCB, assembled) | [pcb/](pcb/README.md) |
| 2. Print the enclosure (translucent PETG shell, PLA base) | [3d/](3d/README.md) |
| 3. Assemble: heat-set inserts, electronics, speaker, LED band, battery | [3d/README.md](3d/README.md#assembly-notes) and the Instructable |
| 4. Test the hardware over USB serial | [test-firmware/](test-firmware/README.md) |
| 5. Set up your own Firebase backend (~30 min, one script) | [docs/firebase-setup.md](docs/firebase-setup.md) |
| 6. Configure, build and flash the firmware | [firmware/](firmware/README.md), [firebase-setup.md §9-10](docs/firebase-setup.md#9-configure-the-firmware) |
| 7. Wi-Fi, activation code, first tale | [firebase-setup.md §11](docs/firebase-setup.md#11-first-start-wi-fi-and-activation), [docs/user-guide.md](docs/user-guide.md) |

The full step-by-step build (supplies, photos and renders for every step) is the TaleLight Instructable, written for
the Instructables "Light up the Night" contest.

**Quick start for the software**, once you have a Firebase project on the Blaze plan with Google sign-in enabled:

```sh
git clone https://github.com/zvikapika/talelight.git && cd talelight
firebase login && gcloud auth login
bash tools/setup_firebase.sh <project-id> <your-google-email> --tz "CET-1CEST,M3.5.0,M10.5.0/3"
cd firmware && pio run -e esp32dev -t upload
```

## Repository

| Path | What |
|---|---|
| [`3d/`](3d/README.md) | enclosure release 1.0.0 (TTP223 touch build, battery holder for 6.5 mm leaf clips): STL + STEP of every printed part, the assembly STEP, LED band template, print settings |
| [`pcb/`](pcb/README.md) | soundapp v4.2 ("AudioApp 4.2", the board of this build: D32, DAC and PAM8403 amp modules on sockets): KiCad 10 project, gerbers, JLC BOM + CPL, schematic PDF, renders, ordering notes, the solder jumpers and the knob-wake fix. `pcb/next/` holds a later revision (v4.5) that is **not used in this build** |
| [`firmware/`](firmware/README.md) | the light's firmware 3.7.63 (PlatformIO, Arduino core 3.3): your backend in `include/user_config.h`, opt-in publishing (`TL_PUBLISH=1` / `TL_ACTIVATE=1`), no remote log |
| [`test-firmware/`](test-firmware/README.md) | serial-console hardware test firmware for the board (prebuilt image in the release) |
| [`firebase/`](firebase/README.md) | Cloud Functions, web app, admin console, deny-all database rules; every project name from config |
| [`tools/`](tools/) | `setup_firebase.sh` (creates and deploys your backend), `publish_firmware.js` (opt-in OTA to your lights) |
| [`docs/`](docs/) | [firebase-setup.md](docs/firebase-setup.md), [user-guide.md](docs/user-guide.md), [architecture.md](docs/architecture.md), [security.md](docs/security.md) |

Releases: [v2.1](https://github.com/zvikapika/talelight/releases/tag/v2.1) (current) has everything for the build on
AudioApp 4.2: the print bundle (release 1.0.0), the AudioApp 4.2 PCB order files, firmware 3.7.63 (source) and the
prebuilt test firmware 1.4.0. v2.0 had the same with AudioApp 4.5 order files (that board is not used in this build). Older: [v1.2](https://github.com/zvikapika/talelight/releases/tag/v1.2) has the print bundle
0.12.0 and the AudioApp 4.2 PCB order files; v1.3-v1.7 added only test firmware builds (1.2.1 → 1.4.0). v1.0 had a
board revision (v4.4) that was never built.

## Status, at the time of writing (December 2026)

- Firmware 3.7.63 is the version active on the original product's lights. The public build differs only in the backend
  address, the time zone setting, the removed remote debug log and the opt-in publish hook.
- The backend setup was tested by deploying this repo into a new, empty Firebase project and running an end-to-end
  check (light activation, tale upload, signed download, OTA): see
  [firebase-setup.md, What was tested](docs/firebase-setup.md#what-was-tested).
- The PCB is AudioApp 4.2 (soundapp v4.2), the board the author's lights were built and tested on. It needs two solder
  jumpers and one small change to the screen module for knob wake (the module's push-button pull-up comes off):
  [pcb/README.md](pcb/README.md#knob-wake-on-v42-btn39-up--remove-the-screen-modules-push-button-pull-up). Leave the
  light's **Board revision** at `up to v4.3` (the default). A newer board revision exists in `pcb/next/`; it is not
  used in this build.
- The LED band carries 13 WS2812B LEDs (60 per metre), and the firmware's `LED_COUNT` is 13; the centre pixel (index 6),
  the download scans and the rainbow all derive from it (`firmware/include/led_layout.h`).

## Licence

Hardware (3D, PCB) and documentation: **CC BY-NC-SA 4.0**. Firmware, backend and tools: **PolyForm Noncommercial
1.0.0**. Both allow personal and other non-commercial use, changes and sharing. Details and third-party licences:
[LICENSES.md](LICENSES.md).

TaleLight is a Studio ExMachina design by Zvika Markfeld.
