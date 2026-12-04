#pragma once
// FW 3.7.42 (t_79d49777): a light the admin DELETED resets itself to a new
// device. Pure decision logic (no Arduino), native-tested in
// test/test_deleted_reset.
//
// The server answers a request signed by a key that was bound to (or pending
// for) a deleted deviceId with HTTP 410, X-TL-Auth: deleted and the JSON body
// {"error":"device_deleted"} (firebase/functions/device_auth.js, tombstone
// tale-light-deleted/<deviceId>, written by adminDeleteDevice). The light
// trusts that only:
//  - over the CA-validated TLS connection to API_BASE (tls_ca.h; a captive
//    portal / DNS hijack never completes the handshake, so it never gets here),
//  - with all three markers at once (status 410 + header + exact JSON body;
//    an HTML 410 page, a 5xx, a timeout or any other 4xx never counts),
//  - seen on TWO deviceState requests in a row at least
//    DELETED_CONFIRM_GAP_MS apart (one glitch can't wipe a light).
// Then: tales + catalog (/messages), /config/device.json, the NVS app
// settings ("tl"), the device key ("tlauth") and the OTA flag ("tlota") are
// erased and the light restarts. Wi-Fi credentials, the touch calibration and
// the crystal state (hardware facts) and the debug-log state stay. The
// deviceId is derived from the MAC and stays the same; the NEW key the light
// makes on the next sync is what makes it a new device (Option A: identity =
// deviceId + activated key; the tombstone only lists the deleted keys).
#include <stddef.h>
#include <stdint.h>

#define DELETED_CONFIRM_GAP_MS  5000UL   // minimum time between the two hits
#define DELETED_CONFIRM_WAIT_MS 5500UL   // what the sync waits before asking again
#define DELETED_BODY_MAX        256      // a longer 410 body is not ours

// True only for OUR "device deleted" answer: code 410, X-TL-Auth "deleted",
// a JSON Content-Type and a body that is exactly a JSON object whose "error"
// is "device_deleted". Null pointers count as absent.
bool tlIsDeletedResponse(int httpCode, const char *xtlAuth, const char *contentType,
                         const char *body, size_t bodyLen);

enum DelStep : uint8_t {
  DEL_NONE = 0,   // not a deleted answer: carry on as usual (state cleared)
  DEL_CONFIRM,    // first hit (or a second one too soon): ask again later
  DEL_WIPE,       // second hit in a row, >= DELETED_CONFIRM_GAP_MS after the first
};

struct DelConfirm {
  uint8_t  hits;
  uint32_t firstMs;
};

// Feed every deviceState answer in order. Any other answer resets the count.
DelStep delConfirmStep(DelConfirm &st, bool deletedAnswer, uint32_t nowMs);

// Only TaleLight's own files may be wiped: /messages and everything under it,
// /config/device.json (+ its .tmp). Anything else on the card is the owner's.
bool tlWipePathAllowed(const char *path);

struct TlWipeStats {
  uint16_t files;     // removed
  uint16_t dirs;      // removed
  uint16_t failed;    // unlink/rmdir that failed (the rest is still attempted)
  uint16_t refused;   // paths tlWipePathAllowed() rejected (never touched)
};

// Removes TaleLight's own files below `mount` (the VFS mount point, "/sd" on
// the light, a temp dir in the native test) with POSIX calls: /messages
// recursively (depth-limited), /config/device.json(.tmp), and /config itself
// only if that leaves it empty. Everything else is left alone.
TlWipeStats tlWipeTaleLightFiles(const char *mount);
