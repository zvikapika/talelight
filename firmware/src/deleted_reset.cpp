// FW 3.7.42: deleted-device reset decision -- see deleted_reset.h.
#include "deleted_reset.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ArduinoJson.h>

bool tlIsDeletedResponse(int httpCode, const char *xtlAuth, const char *contentType,
                         const char *body, size_t bodyLen) {
  if (httpCode != 410) return false;
  if (!xtlAuth || strcmp(xtlAuth, "deleted") != 0) return false;
  // "application/json" or "application/json; charset=utf-8" (Express)
  static const char kJson[] = "application/json";
  if (!contentType || strncmp(contentType, kJson, sizeof(kJson) - 1) != 0) return false;
  const char after = contentType[sizeof(kJson) - 1];
  if (after != 0 && after != ';' && after != ' ') return false;
  if (!body || bodyLen == 0 || bodyLen > DELETED_BODY_MAX) return false;
  StaticJsonDocument<192> doc;
  if (deserializeJson(doc, body, bodyLen)) return false;
  if (!doc.is<JsonObject>()) return false;
  const char *err = doc["error"] | (const char *)nullptr;
  return err && strcmp(err, "device_deleted") == 0;
}

DelStep delConfirmStep(DelConfirm &st, bool deletedAnswer, uint32_t nowMs) {
  if (!deletedAnswer) {
    st.hits = 0;
    st.firstMs = 0;
    return DEL_NONE;
  }
  if (st.hits == 0) {
    st.hits = 1;
    st.firstMs = nowMs;
    return DEL_CONFIRM;
  }
  if ((uint32_t)(nowMs - st.firstMs) < DELETED_CONFIRM_GAP_MS) return DEL_CONFIRM;   // too soon: keep the first
  if (st.hits < 255) st.hits++;
  return DEL_WIPE;
}

static bool under(const char *path, const char *dir) {
  const size_t n = strlen(dir);
  return strncmp(path, dir, n) == 0 && (path[n] == 0 || path[n] == '/');
}

bool tlWipePathAllowed(const char *path) {
  if (!path || path[0] != '/') return false;
  if (strstr(path, "/..") || strstr(path, "//")) return false;
  if (under(path, "/messages")) return true;
  return strcmp(path, "/config/device.json") == 0 || strcmp(path, "/config/device.json.tmp") == 0;
}

// ── the wipe itself (POSIX; FatFs VFS on the light) ─────────────────────────
#define WIPE_PATH_MAX  192
#define WIPE_MAX_DEPTH 4

static bool isDir(const char *full) {
  struct stat st;
  return stat(full, &st) == 0 && S_ISDIR(st.st_mode);
}

// rel = card path ("/messages/..."), full = mount + rel.
static void wipeTree(const char *mount, const char *rel, int depth, TlWipeStats &s) {
  if (!tlWipePathAllowed(rel)) { s.refused++; return; }
  char full[WIPE_PATH_MAX];
  if (snprintf(full, sizeof(full), "%s%s", mount, rel) >= (int)sizeof(full)) { s.failed++; return; }
  if (!isDir(full)) {
    if (access(full, F_OK) != 0) return;   // not there
    if (unlink(full) == 0) s.files++; else s.failed++;
    return;
  }
  if (depth < WIPE_MAX_DEPTH) {
    // Re-open the directory after every removal batch: deleting entries while
    // a FatFs readdir is open is safe on FatFs, but restarting keeps it
    // portable. Each pass removes what it sees; stop when a pass removes nothing.
    for (int pass = 0; pass < 2000; pass++) {   // 8 per pass: up to 16000 entries
      DIR *d = opendir(full);
      if (!d) break;
      char names[8][48];   // small: this recurses on the loop task stack
      int n = 0;
      struct dirent *e;
      while (n < 8 && (e = readdir(d)) != nullptr) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (strlen(e->d_name) >= sizeof(names[0])) { s.failed++; continue; }
        strcpy(names[n++], e->d_name);
      }
      closedir(d);
      if (n == 0) break;
      const uint16_t before = s.files + s.dirs;
      for (int i = 0; i < n; i++) {
        char child[WIPE_PATH_MAX];
        if (snprintf(child, sizeof(child), "%s/%s", rel, names[i]) >= (int)sizeof(child)) { s.failed++; continue; }
        wipeTree(mount, child, depth + 1, s);
      }
      if (s.files + s.dirs == before) break;   // nothing removable left (failures counted)
    }
  }
  if (rmdir(full) == 0) s.dirs++; else s.failed++;
}

TlWipeStats tlWipeTaleLightFiles(const char *mount) {
  TlWipeStats s = {};
  if (!mount) return s;
  wipeTree(mount, "/messages", 0, s);
  wipeTree(mount, "/config/device.json", 0, s);
  wipeTree(mount, "/config/device.json.tmp", 0, s);
  char cfg[WIPE_PATH_MAX];
  if (snprintf(cfg, sizeof(cfg), "%s/config", mount) < (int)sizeof(cfg) && isDir(cfg)) {
    DIR *d = opendir(cfg);
    bool empty = true;
    if (d) {
      struct dirent *e;
      while ((e = readdir(d)) != nullptr) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) { empty = false; break; }
      }
      closedir(d);
    }
    if (empty && rmdir(cfg) == 0) s.dirs++;   // /config is ours only while it holds nothing else
  }
  return s;
}
