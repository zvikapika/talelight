> **Vendored copy** of `exmachina-common-audio-util` 2.2.5 (the version TaleLight FW 3.7.57 pins). In this repo PlatformIO finds it in `firmware/lib/`; the upstream repository and the `git@github.com:...` lines below are private, you don't need them. Licence: PolyForm Noncommercial 1.0.0 (see ../../../LICENSES.md).

# exmachina-common-audio-util

I2S MP3 playback from SPIFFS, SD, any `fs::FS` (e.g. SD_MMC), PROGMEM or a
CBR byte range.

Part of the exmachina shared ESP32 library set — one PlatformIO library per
GitHub repo (not a monorepo), so consuming projects only pull in and compile
the specific modules they actually use via `lib_deps`.

## Two playback paths (as of v2.2.0)

1. **Synchronous, ESP8266Audio-based** (`audioSetup`/`audioPlay*`/
   `audioLoopTick`) — the original path, used by StoryBox and TalkieClockie.
   Simple per-loop pumping, no background task, no seek.
2. **Background-task, Helix-based** (`audioTaskSetup`/`audioTask*`) —
   additive, added for TaleLight-nextgen's seek/jog/resume-from-position
   requirement. Runs its own FreeRTOS decode task + raw legacy I2S writes,
   ported from TaleLight's original bespoke `audio_util.cpp`. See
   `common_audio_util.h`'s "Background task playback" section for why this
   is a separate decoder (ESP8266Audio's `AudioGeneratorMP3` has no clean
   mid-stream seek) and the full API.

**The two paths do not share I2S state — do not call `audioSetup()` and
`audioTaskSetup()` in the same build against the same I2S port.** Pick one
per project depending on whether you need seek.

Existing v2.1.x consumers (StoryBox, TalkieClockie) only ever call path 1's
functions and are unaffected by path 2's addition — no existing function
signature changed; diff the header against any older tag to confirm.

## Usage

```ini
lib_deps =
    git@github.com:zvikapika/exmachina-common-audio-util.git#v2.1.0
```

Pin the tag after `#` so library changes don't ripple silently into a
project's next build.

### SD.h (SPI-mode) vs. SD_MMC (4-bit SDIO)

`audioPlaySdFile()`/`audioPlaySdRange()` are hardcoded to `AudioFileSourceSD`,
which is itself hardcoded to `SD.h`'s SPI-mode global — they cannot serve an
`SD_MMC` mount no matter what pins are passed in, because SD.h and SD_MMC are
two different ESP32 peripherals/drivers (SPI bus vs. the dedicated SDIO
controller). For SD_MMC (or LittleFS, or any other `fs::FS`), use the generic
entry point instead:

```cpp
#include <SD_MMC.h>
audioPlayFsFile(SD_MMC, "/song.mp3");
```

`SD_MMC` (the ESP32 Arduino core global) is itself an `fs::FS`, so it plugs
straight in with no adapter. See `exmachina-common-sd-mmc-util` for mounting
SD_MMC with the speed/width-fallback retry sequence MyFirstJukebox uses.

## Local development against a checkout

```ini
lib_extra_dirs = ../exmachina-common-audio-util
```

Switch back to the pinned git URL before committing.

## Why one repo per module

PlatformIO's git-based `lib_deps` resolves a git URL as exactly ONE library
rooted at the repo root — it does not walk subdirectories the way
`lib_extra_dirs` (a local path) does, and once a library is a dependency,
PlatformIO compiles *every* `.cpp` file in it regardless of which headers a
project actually `#include`s. A prior single-repo-with-many-modules layout
caused unrelated shared modules (and their third-party dependencies) to be
force-compiled into projects that never used them. Splitting into one repo
per module restores true per-module opt-in.
