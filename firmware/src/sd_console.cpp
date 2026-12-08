#include "sd_console.h"
#include "log_util.h"
#include "constants.h"

#if LOG_ENABLED
#include <Arduino.h>
#include <SD.h>
#include "sd_util.h"
#include "catalog_store.h"
#include "touch_sense.h"
#include "common_connect_util.h"
#include "common_debug_util.h"   // the shared console mechanism
#include "rail_bench.h"          // 3.7.61: railpark

static char _line[DEBUG_CMD_BUF_LEN];

// ── Commands ────────────────────────────────────────────────────────────────
// `help`, `heap` and `restart` come from the debug_util library; everything
// below is TaleLight's own. 3.7.20: the catalog is the SD catalog
// (catalog_store.h) -- `tracks` pages through it instead of a RAM array, and
// `fab`/`unfab`/`bench` fabricate a big synthetic catalog for measurements.

static void cmdLs(const char*) {
  File dir = SD.open(SD_MSG_DIR);
  if (!dir) { LOGLN("cannot open " SD_MSG_DIR); return; }
  int n = 0;
  for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
    LOGF("  %-40s %8u\n", e.name(), (unsigned)e.size());
    e.close();
    n++;
  }
  dir.close();
  LOGF("%d file(s)\n", n);
}

// tracks [from] [n] -- list order (visible tales), then the hidden ones.
static void cmdTracks(const char* arg) {
  int from = 0, n = 40;
  if (arg) sscanf(arg, "%d %d", &from, &n);
  LOGF("%d tale(s), %d visible, %d slot(s); rows %d..%d:\n", catCount(), catViewCount(), catSlotCount(),
       from, from + n - 1);
  TrackMeta m;
  for (int i = from; i < from + n && i < catViewCount(); i++) {
    int s = catViewSlot(i);
    if (s < 0 || !catGet(s, m)) { LOGF("  [%4d] slot %d unreadable\n", i, s); continue; }
    LOGF("  [%4d] s%-4d %-24s ord=%-14lld %s%s \"%s\"\n", i, s, m.trackId, (long long)m.playOrder,
         m.fullyPlayed ? "played " : "unplayed ", m.pinned ? "pinned " : "", m.label);
  }
  int slot = -1, hidden = 0;
  while (catNextLive(slot, m)) {
    if (m.hasFile && !m.failed) continue;
    if (hidden++ < n)
      LOGF("  [hide] s%-4d %-24s %s%s \"%s\"\n", slot, m.trackId, m.failed ? "FAILED " : "",
           m.hasFile ? "" : "no-file ", m.label);
  }
  if (hidden) LOGF("%d hidden tale(s)\n", hidden);
}

static void cmdCat(const char* arg) {
  String path = (!arg || !arg[0] || strcmp(arg, "catalog") == 0)
                ? String(CATALOG_PATH) : String(SD_MSG_DIR) + "/" + arg;
  File f = SD.open(path.c_str(), FILE_READ);
  if (!f) { LOGF("cannot open %s\n", path.c_str()); return; }
  LOGF("--- %s (%u bytes) ---\n", path.c_str(), (unsigned)f.size());
  while (f.available()) LOGP((char)f.read());
  LOGLN("");
  f.close();
}

static void cmdFree(const char*) {
  uint64_t tot = SD.totalBytes(), used = SD.usedBytes();
  LOGF("SD: %llu MB used / %llu MB total (%llu MB free)\n",
       used / (1024 * 1024), tot / (1024 * 1024), (tot - used) / (1024 * 1024));
  LOGF("heap: %u free, largest block %u\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
}

static void cmdHex(const char* arg) {
  char name[64] = ""; int n = 64;
  if (arg) sscanf(arg, "%63s %d", name, &n);
  if (!name[0]) { LOGLN("usage: hex <name> [n]"); return; }
  if (n <= 0 || n > 512) n = 64;
  String path = String(SD_MSG_DIR) + "/" + name;
  File f = SD.open(path.c_str(), FILE_READ);
  if (!f) { LOGF("cannot open %s\n", path.c_str()); return; }
  for (int i = 0; i < n && f.available(); i++) LOGF("%02X ", f.read());
  LOGLN("");
  f.close();
}

static void cmdRm(const char* arg) {
  if (!arg || !arg[0]) { LOGLN("usage: rm <name>"); return; }
  String path = String(SD_MSG_DIR) + "/" + arg;
  LOGF("%s %s\n", SD.remove(path.c_str()) ? "removed" : "not found", path.c_str());
}

// Recovery for a tale left truncated by an interrupted download: drop only
// the file (keeping the catalog entry + its played/pin state) and mark it
// file-less, so the next sync re-downloads it.
static void cmdRefetch(const char* arg) {
  if (!arg || !arg[0]) { LOGLN("usage: refetch <id>"); return; }
  int s = catFind(arg);
  if (s < 0) { LOGF("no catalog entry '%s'\n", arg); return; }
  String p = trackFilePath(arg);
  SD.remove(p.c_str());
  catSetFileState(s, false, false);
  catalogCommit();
  LOGF("dropped %s -- re-downloads on the next sync (wake the device)\n", p.c_str());
}

static void cmdDelTrack(const char* arg) {
  if (!arg || !arg[0]) { LOGLN("usage: deltrack <id>"); return; }
  int s = catFind(arg);
  if (s < 0) { LOGF("no catalog entry '%s'\n", arg); return; }
  catRemove(s, true);   // also deletes the .mp3
  catalogCommit();
  LOGF("removed track %s\n", arg);
}

// Reconcile the SD card with the catalog: delete leftover .part files and
// .mp3 files with no catalog entry (names spooled to a temp file, so there is
// no fixed limit), re-check every entry's "has a file" flag (a tale whose
// file is gone is hidden and re-downloaded by the next sync), rebuild the
// index and the list order.
static void cmdPurge(const char*) {
  int parts = 0, orphanFiles = 0, fixed = 0;
  const char* spool = SD_MSG_DIR "/cat/purge.tmp";
  File out = SD.open(spool, FILE_WRITE);
  File dir = SD.open(SD_MSG_DIR);
  if (dir && out) {
    for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
      String name = e.name();
      bool isDir = e.isDirectory();
      e.close();
      if (isDir) continue;
      int slash = name.lastIndexOf('/');
      String base = slash >= 0 ? name.substring(slash + 1) : name;
      if (base.endsWith(".part")) { out.println(base); parts++; continue; }
      if (base.endsWith(".mp3")) {
        String id = base.substring(0, base.length() - 4);
        if (catFind(id.c_str()) < 0) { out.println(base); orphanFiles++; }
      }
    }
  }
  if (dir) dir.close();
  if (out) out.close();
  File in = SD.open(spool, FILE_READ);
  while (in && in.available()) {
    String base = in.readStringUntil('\n');
    base.trim();
    if (!base.length()) continue;
    String p = String(SD_MSG_DIR) + "/" + base;
    SD.remove(p.c_str());
    LOGF("  rm %s\n", p.c_str());
  }
  if (in) in.close();
  SD.remove(spool);

  TrackMeta m;
  int slot = -1;
  while (catNextLive(slot, m)) {
    if (catIsFabricated(m.trackId)) continue;
    bool has = trackFileExists(m.trackId);
    if (has != m.hasFile) {
      LOGF("  %s: has-file %d -> %d\n", m.trackId, m.hasFile, has);
      m.hasFile = has;
      catPut(slot, m);
      fixed++;
    }
  }
  catRebuildIndex();
  catRebuildOrder();
  catalogCommit();
  LOGF("purge: %d .part, %d orphan file(s), %d has-file flag(s) fixed; %d tale(s), %d visible\n",
       parts, orphanFiles, fixed, catCount(), catViewCount());
}

// Bench (3.7.20): fabricate N synthetic tales (ids ~fab-NNNNN, shown in the
// list, never pruned by a sync -- remove with `unfab`), then hold-to-sync to
// get an ev=cat record with that many tales, or `bench` to time browsing.
static void cmdFab(const char* arg) {
  int n = arg ? atoi(arg) : 0;
  if (n <= 0) { LOGLN("usage: fab <n>"); return; }
  uint32_t t0 = millis();
  int made = catFabricate(n);
  catalogCommit();
  LOGF("fabricated %d tale(s) in %lu ms -> %d tale(s), %d visible; heap %u, largest %u "
       "(the screen list refreshes after the next sync or wake)\n",
       made, (unsigned long)(millis() - t0), catCount(), catViewCount(), (unsigned)ESP.getFreeHeap(),
       (unsigned)ESP.getMaxAllocHeap());
}

static void cmdUnfab(const char*) {
  uint32_t t0 = millis();
  int n = catUnfabricate();
  catalogCommit();
  LOGF("removed %d fabricated tale(s) in %lu ms -> %d tale(s)\n", n, (unsigned long)(millis() - t0), catCount());
}

// Time what one browse knob step costs in catalog reads: the selected record
// on every step, plus a 4-row window whenever it scrolls (what main.cpp does;
// the OLED draw itself is unchanged from 3.7.19 and not included).
static void cmdBench(const char* arg) {
  int steps = arg && atoi(arg) > 0 ? atoi(arg) : 200;
  int n = catViewCount();
  if (n == 0) { LOGLN("empty list"); return; }
  uint32_t maxUs = 0, sumUs = 0, winMaxUs = 0;
  int top = 0;
  TrackMeta m;
  CatStats s0 = catStats;
  for (int i = 0; i < steps; i++) {
    int sel = (int)((uint32_t)i * 7919u % (uint32_t)n);   // jumps across the whole list
    if (i % 2) sel = (sel + 1) % n;                         // and single steps
    uint32_t t0 = micros();
    catGet(catViewSlot(sel), m);
    if (sel < top || sel >= top + 4) {
      top = sel >= 3 ? sel - 3 : 0;
      uint32_t w0 = micros();
      for (int r = 0; r < 4 && top + r < n; r++) { TrackMeta rm; catGet(catViewSlot(top + r), rm); }
      uint32_t w = micros() - w0;
      if (w > winMaxUs) winMaxUs = w;
    }
    uint32_t dt = micros() - t0;
    sumUs += dt;
    if (dt > maxUs) maxUs = dt;
  }
  LOGF("bench: %d tale(s), %d steps: avg %.2f ms, max %.2f ms (window load max %.2f ms), %lu reads\n", n, steps,
       sumUs / 1000.0 / steps, maxUs / 1000.0, winMaxUs / 1000.0, (unsigned long)(catStats.reads - s0.reads));
}

// Touch detector state: tracker now + what was measured/armed before the
// last deep sleep (same numbers the "[touch] ..." log lines show).
static void cmdTouch(const char*) {
  touchSenseLog("now");
  LOGF("stats: %s\n", touchSenseStatsJson().c_str());
}

// 3.7.9: stored WiFi networks + cached DHCP lease. "wifi forget" clears the
// cached lease of every stored network (credentials kept), so the next
// connect runs DHCP -- the field fix for a stale lease without erasing WiFi.
static void cmdWifi(const char* arg) {
  while (arg && *arg == ' ') arg++;
  if (arg && strcmp(arg, "forget") == 0) { wifiConnectForgetLease(); return; }
  String ssid; uint8_t ch = 0; IPAddress ip, gw;
  if (wifiConnectGetLast(ssid, ch, ip, gw))
    LOGF("last-successful: \"%s\" ch=%u cached lease ip=%s gw=%s\n", ssid.c_str(), ch,
         ip.toString().c_str(), gw.toString().c_str());
  else
    LOGLN("no stored network");
  LOGF("now: %s\n", wifiConnectNetInfo().c_str());
}

// ── Command table ───────────────────────────────────────────────────────────
static void cmdRailPark(const char*) { railParkBench(); }   // 3.7.61, never returns
void consoleRequestSleep(uint32_t s);                       // main.cpp (3.7.61)
static void cmdSleep(const char* arg) {
  const long s = arg && *arg ? atol(arg) : 0;
  consoleRequestSleep(s > 0 ? (uint32_t)s : 0);
  LOGF("sleep requested (timer %s)\n", s > 0 ? arg : "as planned");
}

static const DebugCommand _commands[] = {
  { "touch",    cmdTouch,    "touch baseline/thresholds now + last pre-sleep measurement" },
  { "wifi",     cmdWifi,     "[forget]  stored network + cached DHCP lease; 'forget' = next connect does DHCP" },
  { "ls",       cmdLs,       "list /messages files + sizes" },
  { "tracks",   cmdTracks,   "[from] [n]  catalog rows in list order + hidden tales" },
  { "cat",      cmdCat,      "catalog|<name>  dump catalog.json (rollback mirror) or a /messages text file" },
  { "free",     cmdFree,     "SD + heap space" },
  { "hex",      cmdHex,      "<name> [n]  first n bytes (default 64) as hex" },
  { "rm",       cmdRm,       "<name>  delete a /messages file" },
  { "refetch",  cmdRefetch,  "<id>  drop a track's file (keeps entry) -> re-downloads" },
  { "deltrack", cmdDelTrack, "<id>  remove a catalog entry + its file" },
  { "purge",    cmdPurge,    "drop .part/orphan files, re-check files, rebuild index + order" },
  { "fab",      cmdFab,      "<n>  bench: add n synthetic tales (~fab-*, kept through syncs)" },
  { "unfab",    cmdUnfab,    "bench: remove all synthetic tales" },
  { "bench",    cmdBench,    "[steps]  time browse knob steps (catalog reads)" },
  { "railpark", cmdRailPark, "bench: VCC_SW with the rail off, unparked vs parked pins (3.7.61); then restarts" },
  { "sleep",    cmdSleep,    "[s]  deep sleep now through the normal sleep path; s > 0 = timer wake after s seconds" },
};

void sdConsoleInit() {
  DebugConsoleConfig cfg;
  cfg.commands     = _commands;
  cfg.commandCount = sizeof(_commands) / sizeof(_commands[0]);
  cfg.lineBuf      = _line;
  cfg.lineBufLen   = sizeof(_line);
  cfg.title        = "TaleLightNextgen";
  debugConsoleSetup(cfg);
  LOGLN("[sd] debug console ready -- type 'help'");
}

bool sdConsolePoll() {
  return debugConsolePoll();
}

#else   // LOG_ENABLED == 0 -- console compiled out
void sdConsoleInit() {}
bool sdConsolePoll() { return false; }
#endif
