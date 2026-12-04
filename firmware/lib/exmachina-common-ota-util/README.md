> **Vendored copy** of `exmachina-common-ota-util` 1.5.0 (the version TaleLight FW 3.7.57 pins). In this repo PlatformIO finds it in `firmware/lib/`; the upstream repository and the `git@github.com:...` lines below are private, you don't need them. Licence: PolyForm Noncommercial 1.0.0 (see ../../../LICENSES.md).

# exmachina-common-ota-util

OTA firmware update from a URL.

Part of the exmachina shared ESP32 library set — one PlatformIO library per
GitHub repo (not a monorepo), so consuming projects only pull in and compile
the specific modules they actually use via `lib_deps`.

## Usage

```ini
lib_deps =
    git@github.com:zvikapika/exmachina-common-ota-util.git#v1.1.0
```

Pin the tag after `#` so library changes don't ripple silently into a
project's next build.

```cpp
otaUpdateFromUrl(binUrl, onStart, [](int pct) {
  // e.g. move a per-percent LED scan pixel / OLED progress readout
});
```

`onProgress` is deduplicated internally — it fires once per distinct
percentage (0-100), not once per raw HTTPUpdate byte-chunk event, so
callers never need their own "did the percent change" bookkeeping.

v1.5.0 adds an optional byte-level callback for animations that must move on
sub-percent progress (called after every chunk written, up to 2 KB each;
throttle inside it):

```cpp
otaSetByteProgress([](uint32_t got, uint32_t total) { /* ... */ });
```

## Local development against a checkout

```ini
lib_extra_dirs = ../exmachina-common-ota-util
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

