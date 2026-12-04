#pragma once

#include <Arduino.h>

// connect_util — project-agnostic staged WiFi connection with an NVS-backed
// network store and WiFiManager portal fallback.
//
// autoConnect() pre-scans (scanFirst, with transient-failure retries), then
// tries the enabled stages in order and returns on first success:
//   S1  WIFI_STAGE_BSSID  — targeted connect using the scan's own BSSID +
//       channel + RSSI, strongest stored network first (mesh-aware). The
//       last-successful network also reuses its cached DHCP lease, skipping
//       DHCP entirely — bounded by wifiConnectSetLeasePolicy() and verified
//       right after association (gateway ARP, optional DNS+TCP probe); a lease
//       the network no longer honours is dropped and the same AP is rejoined
//       with DHCP. When the scan is unusable this degrades to the cached
//       BSSID + channel fast path.
//   S2  WIFI_STAGE_SSID   — last-successful network via SSID + passphrase
//       (scan-failure fallback only; redundant when S1 ran from a scan)
//   S3  WIFI_STAGE_MULTI  — WiFiMulti across all stored networks (also covers
//       hidden SSIDs, which never appear in a scan)
//   S4  WIFI_STAGE_PORTAL — WiFiManager configuration portal (opened directly
//       when the scan proved no stored network is in range)
// On success of any stage, the connected network (ssid, passphrase, live BSSID,
// channel and DHCP lease) is persisted to NVS as the new last-successful entry.
#define WIFI_STAGE_BSSID   0x01
#define WIFI_STAGE_SSID    0x02
#define WIFI_STAGE_MULTI   0x04
#define WIFI_STAGE_PORTAL  0x08
#define WIFI_STAGE_ALL     (WIFI_STAGE_BSSID | WIFI_STAGE_SSID | WIFI_STAGE_MULTI | WIFI_STAGE_PORTAL)

// Cached-lease defaults (v1.3.0), used unless wifiConnectSetLeasePolicy() says
// otherwise. 12 reuses ~ 12 h for a device that wakes hourly.
#define WIFI_LEASE_DEFAULT_MAX_REUSES  12
#define WIFI_LEASE_DEFAULT_MAX_AGE_S   (12UL * 3600UL)
#define WIFI_LEASE_DEFAULT_PROBE_MS    2500

// Configure the module before the first autoConnect(). nvsNamespace must be
// unique per project (it isolates this project's stored networks in NVS).
// apSsidTemplate is a printf format: a "%s" (product name) followed by six
// "%02x" (MAC bytes), or (v1.5.0+) by exactly THREE byte conversions, which
// are filled with the LAST three MAC bytes, e.g. "%sAP-%02X%02X%02X" ->
// "TaleLightAP-A1B2C3" (short enough for one OLED line; doesn't expose the
// full MAC). Any other conversion count gets all six bytes, as before.
// scanFirst (default on): run a quick scan before S1 and skip S1–S3 entirely
// when none of the stored SSIDs are visible — a new environment reaches the
// portal in the scan time (~2–3 s) instead of sitting through every stage
// timeout. Pass false to always attempt every stage.
void wifiConnectSetup(const char* nvsNamespace,
                      const char* apSsidTemplate = "%sAP-%02x%02x%02x%02x%02x%02x",
                      const char* apPassphrase   = "12345678",
                      uint16_t    portalTimeoutSecs = 300,
                      uint32_t    s1TimeoutMs    = 5000,
                      uint32_t    s2TimeoutMs    = 8000,
                      uint32_t    multiTimeoutMs = 10000,
                      bool        scanFirst      = true);

// Optional UI/LED hooks. onWaiting is called repeatedly while the S4 portal waits
// for the user; onDone is called once after the staged attempt finishes.
void wifiConnectSetCallbacks(void (*onWaiting)(), void (*onDone)(bool connected));

// ── Optional custom captive-portal fields ──────────────────────────────────
// Register extra fields (e.g. a text input, or an HTML <select> for a fixed
// set of choices) to render on the S4 WiFiManager portal alongside the
// WiFi SSID/password fields — for project-specific config that needs to be
// set at the same time as WiFi (e.g. "which server should this device talk
// to?"). Call BEFORE autoConnect(); a no-op call (never registering any
// field) changes nothing — existing callers (talelight/storybox) are
// unaffected. Fields persist in NVS under cfgNvsNamespace, independent of
// the WiFi credential store, so re-provisioning WiFi doesn't require
// re-entering them unless the portal actually runs and a value changes.
//
// id must be a stable identifier (used as both the HTML field name and the
// NVS key) — keep it short, alphanumeric. label is the human-readable
// prompt shown above the field. defaultValue pre-fills the field with
// whatever's currently stored (or this literal on first-ever boot).
void wifiConnectAddParam(const char* id, const char* label,
                         const char* defaultValue, int maxLength = 64);

// Convenience wrapper: registers a field rendered as an HTML <select>
// dropdown with the given fixed choices, instead of a free-text input.
// choices/choiceCount describe the option list; whichever one matches the
// currently-stored value (or defaultValue on first boot) is pre-selected.
void wifiConnectAddSelectParam(const char* id, const char* label,
                               const char** choices, int choiceCount,
                               const char* defaultValue);

// Reads back a registered field's current value — either what the user
// just submitted (if the portal ran this boot) or whatever was previously
// stored in NVS (if it didn't run, or ran but this particular field wasn't
// changed). Returns defaultValue's original string if the field was never
// registered or nothing has ever been stored. Safe to call any time after
// wifiConnectSetup(), including before autoConnect() ever runs.
String wifiConnectGetParamValue(const char* id);

// Run the staged connection. stageMask selects which stages are enabled.
boolean autoConnect(const char* productName, uint8_t stageMask = WIFI_STAGE_ALL);

// Wipe all stored credentials: this project's NVS network list and WiFiManager's store.
void autoConnectDeleteAllCredentials();

// ── Provisioning hotspot identity ─────────────────────────────────────────────
// The SSID and passphrase the S4 portal will advertise: apSsidTemplate from
// wifiConnectSetup() filled with productName and the eFuse MAC.
//
// Pure functions of configuration + MAC — safe to call at any point after
// wifiConnectSetup(), including long before the portal opens (or when it never
// does), so a display can show the user which hotspot to look for. Callers
// should not rebuild this string themselves; that duplication is what these
// exist to remove.
String wifiConnectApName(const char* productName);
String wifiConnectApPass();

// ── Read-only views of the stored network list (for debug/serial consoles) ────

// Copies up to `max` stored SSIDs into `out`, most-recently-successful first.
// Returns how many were written.
int wifiConnectListSsids(String* out, int max);

// Details of the last-successful network (index 0), including the cached DHCP
// lease used to skip DHCP on reconnect. Returns false when nothing is stored.
bool wifiConnectGetLast(String& ssid, uint8_t& channel, IPAddress& ip, IPAddress& gw);

// ── Cached DHCP lease ("DHCP skip") policy + recovery — v1.3.0 ──────────────
// S1 re-applies the last-successful network's previous lease statically to
// save the ~1-2 s of DHCP. That is only safe while the DHCP server still
// considers the lease ours: guest/enterprise WLANs with short leases, DHCP
// snooping or ARP inspection let a client associate but drop its IP traffic,
// so every TCP connect fails. Guards (all on by default):
//  - a lease is re-applied at most maxReuses times after a real DHCP, and not
//    when older than maxAgeSecs (only checked when the RTC holds a real date);
//    maxReuses 0 = always DHCP. Entries stored by v1.0/v1.1 (no reuse count)
//    always refresh once.
//  - right after a cached-lease connect the gateway must answer ARP within
//    probeTimeoutMs; if probeHost is set it must also resolve and accept a TCP
//    connect on probePort. A failure drops the lease (in NVS too) and rejoins
//    the same AP with DHCP.
// Call any time before autoConnect(). Not calling it = the defaults above, no
// host probe.
void wifiConnectSetLeasePolicy(uint16_t maxReuses = WIFI_LEASE_DEFAULT_MAX_REUSES,
                               uint32_t maxAgeSecs = WIFI_LEASE_DEFAULT_MAX_AGE_S,
                               const char* probeHost = nullptr,
                               uint16_t probePort = 443,
                               uint32_t probeTimeoutMs = WIFI_LEASE_DEFAULT_PROBE_MS);

// True when connected AND the current connection re-applied a cached lease
// (no DHCP ran). Use it to decide on wifiConnectRenewLease() after a
// connection-level failure (e.g. HTTPClient code < 0).
bool wifiConnectLeaseWasCached();

// Drop the current network's cached lease, reconnect to it with DHCP and store
// the fresh lease. Returns true when connected again. Blocking (~2-16 s).
bool wifiConnectRenewLease();

// ── Optional abort check (v1.4.0) ────────────────────────────────────────────
// For callers that must be able to give up a connect early (e.g. a background
// sync the user interrupts). shouldAbort() is polled from autoConnect()'s
// waits (association every 20 ms instead of 100 ms, gateway ARP probe, between
// scan attempts and stages); once it returns true autoConnect() stops at the
// next of those points and returns false (true if it had already joined), and
// wifiConnectAborted() is true
// until the next autoConnect(). A blocking scan in progress is NOT interrupted
// by this library: the caller may call esp_wifi_scan_stop() from its own task,
// which ends the scan early. A cached lease is never judged (forgotten) on a
// probe that was cut short by an abort. nullptr (the default) = no checks,
// exactly the v1.3.0 behaviour. The pointer is read on every check, so it may
// be set/cleared around individual autoConnect() calls.
void wifiConnectSetAbortCheck(bool (*shouldAbort)());
bool wifiConnectAborted();

// Clear the cached lease of every stored network (credentials kept): the next
// connect runs DHCP. For serial/debug consoles.
void wifiConnectForgetLease();

// One-line summary of the live connection for failure logs:
// "ssid=.. ip=.. gw=.. sn=.. dns=.. rssi=.. lease=cached(reuse N)|dhcp".
String wifiConnectNetInfo();
