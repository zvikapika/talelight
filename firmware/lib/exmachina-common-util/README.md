> **Vendored copy** of `exmachina-common-util` 1.3.0 (the version TaleLight FW 3.7.57 pins). In this repo PlatformIO finds it in `firmware/lib/`; the upstream repository and the `git@github.com:...` lines below are private, you don't need them. Licence: PolyForm Noncommercial 1.0.0 (see ../../../LICENSES.md).

# exmachina-common-util

ESP32 helpers: timing, restart, HTTPS GET, base64url, SHA-256 MAC hashing,
device id, temporary brownout-detector disable.

Part of the exmachina shared ESP32 library set — one PlatformIO library per
GitHub repo (not a monorepo), so consuming projects only pull in and compile
the specific modules they actually use via `lib_deps`.

## Usage

```ini
lib_deps =
    git@github.com:zvikapika/exmachina-common-util.git#v1.3.0
```

Pin the tag after `#` so library changes don't ripple silently into a
project's next build.

## Brownout-boot-loop fix: disableBrownoutTemporarily()

If your board resets in a tight loop right when a peripheral rail (audio
amp + LED strip, gated by one power-enable pin) powers up -- and the loop
stops the moment you unplug the current-hungry peripheral -- that's the
ESP32's hardware brownout detector tripping on the rail's inrush current
sag, not a software crash. Call this as the ABSOLUTE FIRST line of
`setup()`, before the power-up call:

```cpp
#include <common_util.h>

void setup() {
  disableBrownoutTemporarily();  // must run BEFORE any peripheral rail power-up
  // ... pinMode(PERIPHERAL_POWER_PIN, OUTPUT); digitalWrite(..., HIGH); ...
}
```

Brownout detection re-enables itself automatically after the grace window
(default 3000ms, override via the one argument) via an `esp_timer` one-shot
-- no manual re-enable call needed. See the header comment on
`disableBrownoutTemporarily()` for the full mechanism and trade-offs.

## Local development against a checkout

```ini
lib_extra_dirs = ../exmachina-common-util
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

