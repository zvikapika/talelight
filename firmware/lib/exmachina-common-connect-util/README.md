> **Vendored copy** of `exmachina-common-connect-util` 1.5.0 (the version TaleLight FW 3.7.57 pins). In this repo PlatformIO finds it in `firmware/lib/`; the upstream repository and the `git@github.com:...` lines below are private, you don't need them. Licence: PolyForm Noncommercial 1.0.0 (see ../../../LICENSES.md).

# exmachina-common-connect-util

Staged WiFi connect (BSSID -> SSID -> WiFiMulti -> WiFiManager portal) with NVS network store.

Part of the exmachina shared ESP32 library set — one PlatformIO library per
GitHub repo (not a monorepo), so consuming projects only pull in and compile
the specific modules they actually use via `lib_deps`.

## Usage

```ini
lib_deps =
    git@github.com:zvikapika/exmachina-common-connect-util.git#v1.4.0
```

Pin the tag after `#` so library changes don't ripple silently into a
project's next build.

## v1.5.0 — short hotspot SSID (last 3 MAC bytes)

An `apSsidTemplate` with exactly four conversions (`"%s"` + three byte
conversions, e.g. `"%sAP-%02X%02X%02X"`) is filled with the product name and
the LAST three MAC bytes (`TaleLightAP-A1B2C3`): short enough for one 128 px
OLED line, and it no longer reveals the full MAC. Any other template gets all
six bytes exactly as before (the default is unchanged). Used by
TaleLight-nextgen FW 3.7.47.

## v1.4.0 — optional abort check

`wifiConnectSetAbortCheck(bool (*shouldAbort)())`: `autoConnect()` polls it
in its waits (association every 20 ms, gateway ARP probe, between scan
attempts, candidates and stages) and gives up at the next of those points
(`wifiConnectAborted()` then true). A probe cut short by an abort never
forgets a cached lease. A blocking scan isn't interrupted by the library; the
caller can end it with `esp_wifi_scan_stop()` from its own task. Not set
(nullptr, the default) = exactly v1.3.0. Used by TaleLight-nextgen FW 3.7.32
to abort a background sync when the user touches the light.

## v1.3.0 — cached DHCP lease safety

S1 re-applies the last-successful network's previous DHCP lease statically
("DHCP skip"). Up to v1.1.0 that lease was re-stored on every cached connect,
so a network was never asked for DHCP again; on guest/enterprise WLANs (short
leases, DHCP snooping, ARP inspection) the device associated but got no IP
traffic. v1.3.0: a reuse cap (default 12) and optional max age, a post-connect
probe (gateway ARP, plus DNS + TCP to an optional probe host) that falls back
to DHCP on the same AP, and `wifiConnectRenewLease()` /
`wifiConnectLeaseWasCached()` / `wifiConnectForgetLease()` /
`wifiConnectNetInfo()` for callers. Entries stored by older versions refresh
via DHCP once. API is additive; behaviour changes only in when DHCP runs.

## Local development against a checkout

```ini
lib_extra_dirs = ../exmachina-common-connect-util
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

