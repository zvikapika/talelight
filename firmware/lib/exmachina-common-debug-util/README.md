> **Vendored copy** of `exmachina-common-debug-util` 1.0.0 (the version TaleLight FW 3.7.57 pins). In this repo PlatformIO finds it in `firmware/lib/`; the upstream repository and the `git@github.com:...` lines below are private, you don't need them. Licence: PolyForm Noncommercial 1.0.0 (see ../../../LICENSES.md).

# exmachina-common-debug-util

Serial command console; register a command table, poll each loop.

Part of the exmachina shared ESP32 library set — one PlatformIO library per
GitHub repo (not a monorepo), so consuming projects only pull in and compile
the specific modules they actually use via `lib_deps`.

## Usage

```ini
lib_deps =
    git@github.com:zvikapika/exmachina-common-debug-util.git#v1.0.0
```

Pin the tag after `#` so library changes don't ripple silently into a
project's next build.

## Local development against a checkout

```ini
lib_extra_dirs = ../exmachina-common-debug-util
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

