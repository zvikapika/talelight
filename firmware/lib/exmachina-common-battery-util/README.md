> **Vendored copy** of `exmachina-common-battery-util` 1.0.1 (the version TaleLight FW 3.7.57 pins). In this repo PlatformIO finds it in `firmware/lib/`; the upstream repository and the `git@github.com:...` lines below are private, you don't need them. Licence: PolyForm Noncommercial 1.0.0 (see ../../../LICENSES.md).

# exmachina-common-battery-util

Legacy-ADC1 battery-voltage read for ESP32 products with a resistive
divider from VBAT into an ADC1-capable pin (e.g. the Lolin D32's prebuilt
divider onto GPIO36 / ADC1_CHANNEL_0, or a custom onboard divider like
TalkieClockie's onto GPIO35 / ADC1_CHANNEL_7).

Part of the exmachina shared ESP32 library set — one PlatformIO library per
GitHub repo (not a monorepo), so consuming projects only pull in and compile
the specific modules they actually use via `lib_deps`.

## Usage

```ini
lib_deps =
    git@github.com:zvikapika/exmachina-common-battery-util.git#v1.0.0
```

Pin the tag after `#` so library changes don't ripple silently into a
project's next build.

```cpp
uint32_t mv = readBatteryMv(BATTERY_ADC_CHANNEL_NUM, BATTERY_DIVIDER_RATIO);
if (isBatteryLow(BATTERY_ADC_CHANNEL_NUM, BATTERY_DIVIDER_RATIO, BATTERY_LOW_MV)) {
  // ...
}
```

Channel, divider ratio, threshold, and sample count are all runtime
parameters, not compiled-in constants — each product keeps its own pin/
divider/threshold values in its own `constants.h` and passes them in, so
one library serves boards wired completely differently.

The ADC1 channel is a plain `int`, not the driver's `adc1_channel_t` enum,
so this header stays includable from host-only unit-test builds that never
link against the ESP32 framework (`driver/adc.h` isn't available there).

## Why the legacy ADC1 driver

IDF 5.x / Arduino-ESP32 3.x's `initArduino()` boot path initializes the
legacy ADC1 driver before `setup()` runs (its random-seed path). Once
legacy is active, the new `driver_ng` API (`adc_oneshot_*`,
`analogReadMilliVolts()`) is rejected outright with "CONFLICT! driver_ng
is not allowed to be used with the legacy driver" — an abort/reboot loop,
not a soft failure. Staying fully on the legacy API (`adc1_config_width` /
`adc1_config_channel_atten` / `adc1_get_raw`) avoids the conflict
entirely. These functions are deprecated but present in IDF 5.x and
compile with only a warning.

(TalkieClockie and StoryBox had each independently hit and solved this
exact conflict with near-identical code before this library existed —
this merges both into one shared module instead of two copies drifting
apart.)

## Local development against a checkout

```ini
lib_extra_dirs = ../exmachina-common-battery-util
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
