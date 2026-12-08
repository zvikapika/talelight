#include "sd_util.h"
#include "log_util.h"
#include "remote_log.h"
#include "catalog_json.h"
#include "device_config.h"   // 3.7.25: /config/device.json parse/format
#include <SPI.h>
#include <SD.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>
#include <ArduinoJson.h>
#include "net_diag.h"
#include "sd_guard.h"   // 3.7.39: fail-fast disk guard
#include "ff.h"
#include "diskio_impl.h"
#include "tls_ca.h"   // 3.7.21: CA-validated downloads
#include "dl_resume.h"   // 3.7.53: Range resume + fresh signed URLs

static bool _sdReady = false;
// 3.7.39: fail-fast guard around the SPI SD driver (sd_guard.h).
static SdGuard  _guard;
static uint8_t  _sdFault = SDF_NONE;
static uint8_t  _guardPdrv = 0xFF;
static uint32_t _mountMs = 0;
static uint8_t  _mountTries = 0;
static volatile bool _guardLatchedNow = false;
static uint32_t _dlLastBodyMs = 0;   // 3.7.23: body transfer time of the last successful download
static uint32_t _dlLastBytes = 0;
uint32_t downloadLastBodyMs() { return _dlLastBodyMs; }
uint32_t downloadLastBytes()  { return _dlLastBytes; }
static bool _dlLastAborted = false;    // 3.7.32
bool downloadLastAborted() { return _dlLastAborted; }

// SPI.begin/SD.begin sequencing ported from StoryBox's sd_util.cpp -- this
// classic-ESP32 board (Lolin D32) has no SDIO/SD_MMC peripheral wiring at
// all, unlike the old ESP32-S3 TaleLight hardware, so SD_MMC.setPins()/
// .begin() are replaced entirely with an explicit SPI bus + SD.begin(CS).
// 3.7.20: max_files 5 -> SD_MAX_OPEN_FILES (the catalog keeps rec/idx/ord
// open; a sync adds the pending list, the sort's two temp files or a
// download's .part).
// 3.7.39: fail fast. FW <= 3.7.38 mounted once and then let every SD call
// run the driver's full retry/re-init path on a card that stopped answering
// (~1-7 s per call, see sd_guard.h) -- 47.6 s on a bad card before the light
// was usable. Now:
//  - the mount is retried ONCE, and only when the first attempt failed fast
//    (SD_MOUNT_RETRY_IF_UNDER_MS);
//  - after the mount the driver's disk callbacks run through SdGuard: no
//    re-init inside a wake, one retry per failed op, SD_FAIL_BUDGET_MS of
//    failing I/O at most; then the card is off for this wake (sdReady() =
//    false, every disk op fails at once) and sdFault() says why.
// The driver's own functions (sd_diskio.cpp, global C++ linkage, no header).
DSTATUS ff_sd_initialize(uint8_t pdrv);
DSTATUS ff_sd_status(uint8_t pdrv);
DRESULT ff_sd_read(uint8_t pdrv, uint8_t *buffer, DWORD sector, UINT count);
DRESULT ff_sd_write(uint8_t pdrv, const uint8_t *buffer, DWORD sector, UINT count);
DRESULT ff_sd_ioctl(uint8_t pdrv, uint8_t cmd, void *buff);

static void guardNote(bool ok, uint32_t t0) {
  if (_guard.note(ok, millis() - t0)) _guardLatchedNow = true;
}
static DSTATUS gInit(unsigned char p) {
  if (!_guard.allowReinit()) {
    if (_guard.dead()) _guardLatchedNow = true;
    return STA_NOINIT;
  }
  return ff_sd_initialize(p);
}
static DSTATUS gStatus(unsigned char p) {
  if (!_guard.allowOp()) return STA_NOINIT;
  uint32_t t0 = millis();
  DSTATUS s = ff_sd_status(p);
  guardNote(!(s & STA_NOINIT), t0);
  return s;
}
static DRESULT gRead(unsigned char p, unsigned char *b, uint32_t sector, unsigned n) {
  if (!_guard.allowOp()) return RES_NOTRDY;
  uint32_t t0 = millis();
  DRESULT r = ff_sd_read(p, b, sector, n);
  guardNote(r == RES_OK, t0);
  return r;
}
static DRESULT gWrite(unsigned char p, const unsigned char *b, uint32_t sector, unsigned n) {
  if (!_guard.allowOp()) return RES_NOTRDY;
  uint32_t t0 = millis();
  DRESULT r = ff_sd_write(p, b, sector, n);
  guardNote(r == RES_OK, t0);
  return r;
}
static DRESULT gIoctl(unsigned char p, unsigned char cmd, void *buff) {
  if (cmd == CTRL_SYNC) {
    if (!_guard.allowOp()) return RES_NOTRDY;
    uint32_t t0 = millis();
    DRESULT r = ff_sd_ioctl(p, cmd, buff);
    guardNote(r == RES_OK, t0);
    return r;
  }
  return ff_sd_ioctl(p, cmd, buff);   // sector count/size: no card traffic
}
static const ff_diskio_impl_t kGuardedImpl = {&gInit, &gStatus, &gRead, &gWrite, &gIoctl};

static bool mountOnce() {
  // The drive SD.begin() -> sdcard_init() will take (the first free one).
  BYTE pdrv = 0xFF;
  if (ff_diskio_get_drive(&pdrv) != ESP_OK) pdrv = 0xFF;
  _mountTries++;
  if (!SD.begin(SD_CS_PIN, SPI, 4000000, SD_MOUNT_POINT, SD_MAX_OPEN_FILES)) return false;
  _guardPdrv = pdrv;
  if (pdrv != 0xFF) {
    ff_diskio_register(pdrv, &kGuardedImpl);   // replaces the driver's table (copied), same functions behind the guard
    _guard.markMounted();
  }
  return true;
}

static bool _spiBegun = false;   // 3.7.61: SPI.begin() ran this boot (sdPowerDown())

void sdPowerDown() {
  if (!_spiBegun) return;
  // Unmount: the card gets GO_IDLE and CS is deselected (left a HIGH output;
  // rail_power.cpp floats the SPI pins right after, bus_park.h).
  SD.end();
  SPI.end();
  _spiBegun = false;
  _sdReady = false;
}

bool setupSD() {
  SdGuardCfg gc;
  gc.maxFails = SD_GUARD_MAX_FAILS;
  gc.failBudgetMs = SD_FAIL_BUDGET_MS;
  _guard.configure(gc);
  _guard.reset();
  _sdFault = SDF_NONE;
  _mountTries = 0;
  const uint32_t t0 = millis();
  SPI.begin(SD_CLK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);
  _spiBegun = true;
  bool ok = mountOnce();
  if (!ok) {
    const uint32_t first = millis() - t0;
    if (sdMountRetryWorthIt(first, SD_MOUNT_RETRY_IF_UNDER_MS)) {
      LOGF("SD: mount failed (%lu ms) -- one retry\n", (unsigned long)first);
      delay(SD_MOUNT_RETRY_GAP_MS);
      ok = mountOnce();
    }
  }
  _mountMs = millis() - t0;
  if (!ok) {
    _sdFault = SDF_NO_CARD;
    LOGF("SD: mount failed (no card / not FAT32 / contacts?) -- %u attempt(s), %lu ms\n", (unsigned)_mountTries,
         (unsigned long)_mountMs);
    return false;
  }
  _sdReady = true;
  if (!SD.exists(SD_MSG_DIR)) SD.mkdir(SD_MSG_DIR);
  if (!sdReady()) {   // the card stopped answering right after the mount
    LOGF("SD: mounted, then I/O failed -- card off for this wake (%lu ms)\n", (unsigned long)(millis() - t0));
    return false;
  }
  LOGF("SD ready, %llu MB (mount %lu ms, %u attempt(s))\n", SD.cardSize() / (1024ULL * 1024ULL),
       (unsigned long)_mountMs, (unsigned)_mountTries);
  return true;
}

bool sdReady() {
  if (_sdReady && _guard.dead()) {
    _sdReady = false;
    _sdFault = SDF_IO;
  }
  if (_guardLatchedNow) {
    _guardLatchedNow = false;
    LOGF("[sd] card stopped answering: %u failed disk op(s), %lu ms in them, %lu op(s) -- SD off for this wake "
         "(card failing / loose? test it in a PC)\n",
         (unsigned)_guard.failures(), (unsigned long)_guard.failMs(), (unsigned long)_guard.ops());
  }
  return _sdReady;
}

uint8_t sdFault() { sdReady(); return _sdFault; }
uint32_t sdMountMs() { return _mountMs; }
uint16_t sdGuardFailures() { return _guard.failures(); }
uint32_t sdGuardFailMs() { return _guard.failMs(); }

// ── CatIo over ESP-IDF VFS file descriptors ─────────────────────────────────
namespace {
class SdCatIo : public CatIo {
 public:
  SdCatIo() { for (int i = 0; i < CH_COUNT; i++) fd_[i] = -1; }
  bool open(uint8_t h, const char *path, uint8_t mode) override {
    close(h);
    char full[CAT_PATH_MAX + 8];
    snprintf(full, sizeof(full), SD_MOUNT_POINT "%s", path);
    int fl = mode == CM_READ ? O_RDONLY : (mode == CM_RW ? O_RDWR : (O_RDWR | O_CREAT | O_TRUNC));
    fd_[h] = ::open(full, fl, 0644);
    return fd_[h] >= 0;
  }
  void close(uint8_t h) override { if (fd_[h] >= 0) { ::close(fd_[h]); fd_[h] = -1; } }
  bool isOpen(uint8_t h) override { return fd_[h] >= 0; }
  bool readAt(uint8_t h, uint32_t off, void *buf, uint32_t n) override {
    if (fd_[h] < 0 || lseek(fd_[h], off, SEEK_SET) != (off_t)off) return false;
    uint8_t *p = (uint8_t *)buf;
    while (n) { ssize_t r = ::read(fd_[h], p, n); if (r <= 0) return false; p += r; n -= r; }
    return true;
  }
  bool writeAt(uint8_t h, uint32_t off, const void *buf, uint32_t n) override {
    if (fd_[h] < 0 || lseek(fd_[h], off, SEEK_SET) != (off_t)off) return false;
    const uint8_t *p = (const uint8_t *)buf;
    while (n) { ssize_t w = ::write(fd_[h], p, n); if (w <= 0) return false; p += w; n -= w; }
    return true;
  }
  uint32_t size(uint8_t h) override {
    struct stat st;
    if (fd_[h] < 0 || fstat(fd_[h], &st) != 0) return 0;
    return (uint32_t)st.st_size;
  }
  void flush(uint8_t h) override { if (fd_[h] >= 0) fsync(fd_[h]); }
  bool exists(const char *p) override { return SD.exists(p); }
  bool remove(const char *p) override { return SD.remove(p); }
  bool rename(const char *a, const char *b) override { return SD.rename(a, b); }
  bool mkdir(const char *p) override { return SD.mkdir(p); }
 private:
  int fd_[CH_COUNT];
};
SdCatIo gIo;
}  // namespace

CatIo *sdCatIo() { return &gIo; }

static bool copyFile(const char *from, const char *to) {
  File in = SD.open(from, FILE_READ);
  if (!in) return false;
  SD.remove(to);
  File out = SD.open(to, FILE_WRITE);
  if (!out) { in.close(); return false; }
  uint8_t buf[256];
  bool ok = true;
  while (ok && in.available()) {
    int n = in.read(buf, sizeof(buf));
    if (n <= 0) break;
    ok = out.write(buf, n) == (size_t)n;
  }
  in.close(); out.close();
  return ok;
}

// ── Catalog lifecycle ───────────────────────────────────────────────────────
void catalogLoad() {
  if (!sdReady()) { LOGLN("[cat] SD not ready -- catalog not loaded"); return; }
  uint32_t t0 = millis();
  if (!catBegin(&gIo, SD_MSG_DIR)) { LOGLN("[cat] open FAILED"); return; }
  LOGF("[cat] %d tale(s), %d visible, %d slot(s) (%lu ms)\n", catCount(), catViewCount(), catSlotCount(),
       (unsigned long)(millis() - t0));

  // catalog.json not written by us (or our mirror of another generation):
  //  - first boot of 3.7.20 -> migrate (no re-downloads: hasFile = file exists)
  //  - after a rollback, the older firmware rewrote it -> merge its state back
  if (SD.exists(CATALOG_PATH) && !catMirrorIsCurrent(CATALOG_PATH)) {
    bool first = catSlotCount() == 0;
    t0 = millis();
    // the pre-3.7.20 copy is written once and never overwritten
    const char *bak = (first && !SD.exists(CATALOG_BACKUP_PATH)) ? CATALOG_BACKUP_PATH : CATALOG_REIMPORT_COPY_PATH;
    bool copied = copyFile(CATALOG_PATH, bak);
    int n = -1;
    if (gIo.open(CH_AUX, CATALOG_PATH, CM_READ)) {
      CatFileSource src(&gIo, CH_AUX);
      n = catImportJson(src);
      gIo.close(CH_AUX);
    }
    bool mirrored = catWriteMirror(CATALOG_PATH);
    uint32_t ms = millis() - t0;
    LOGF("[cat] %s catalog.json: %d entr%s (copy %s: %s), mirror %s, %lu ms -> %d tale(s), %d visible\n",
         first ? "migrated" : "re-imported", n, n == 1 ? "y" : "ies", bak, copied ? "ok" : "FAILED",
         mirrored ? "written" : "FAILED", (unsigned long)ms, catCount(), catViewCount());
    int32_t v[] = {n, catViewCount(), (int32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                   (int32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), -1, -1, -1, -1, -1, (int32_t)ms};
    remoteLogAdd(RL_CAT, first ? CATLOG_MIGRATED : CATLOG_REIMPORTED, 0, v, sizeof(v) / sizeof(*v));
  } else if (!SD.exists(CATALOG_PATH) && catCount() > 0) {
    catWriteMirror(CATALOG_PATH);   // keep a rollback copy around
  }
}

void catalogCommit() {
  if (!sdReady() || !catReady()) return;
  if (catMirrorDirty()) catWriteMirror(CATALOG_PATH);
  catFlush();
}

String trackFilePath(const char *trackId) {
  return String(SD_MSG_DIR) + "/" + trackId + ".mp3";
}

bool trackFileExists(const char *trackId) {
  if (!sdReady()) return false;
  return SD.exists(trackFilePath(trackId).c_str());
}

uint64_t sdFreeBytes() {
  if (!sdReady()) return 0;
  uint64_t tot = SD.totalBytes(), used = SD.usedBytes();
  return tot > used ? tot - used : 0;
}

// The in-progress download path. A transfer streams here and is renamed to the
// real .mp3 only once verified complete, so a partial file never sits at the
// real path masquerading as playable.
static String trackPartPath(const char *trackId) {
  return String(SD_MSG_DIR) + "/" + trackId + ".part";
}

// ── Download ───────────────────────────────────────────────────────────────
// Streams the HTTP body straight to SD through a fixed buffer -- the whole
// file is NEVER held in RAM. No PSRAM on this board (classic Lolin D32, no
// PSRAM chip), unlike the old ESP32-S3 hardware, so DL_CHUNK_BYTES comes off
// a plain heap malloc (4 KB fallback; no stack buffer, since 3.7.53 the
// fresh-URL request can run inside a download).
//
// FW 3.7.53: the attempt loop is dl_resume.cpp (native-tested):
// Range resume on a stall / dropped connection, and a fresh signed URL
// (freshFn -> signed GET /trackUrl) when the audio URL expired or is refused
// (400/401/403). The TLS client lives on the heap only while a request is
// open, so the fresh-URL request never runs next to a second TLS session.
namespace {

class HttpDlTransport : public DlTransport {
 public:
  ~HttpDlTransport() override { end(); }
  int begin(const char *url, uint32_t from) override {
    end();
    client_ = new WiFiClientSecure();
    http_ = new HTTPClient();
    if (!client_ || !http_) { end(); return -1000; }
    client_->setCACertBundle(TLS_CA_BUNDLE, TLS_CA_BUNDLE_LEN);   // 3.7.21: was setInsecure()
    largest_ = ESP.getMaxAllocHeap();
    if (!http_->begin(*client_, url)) { LOGLN("[dl] http.begin failed"); end(); return -1001; }
    http_->setTimeout(15000);
    static const char *hdrs[] = {"Content-Range"};
    http_->collectHeaders(hdrs, 1);
    if (from > 0) {
      char r[32];
      snprintf(r, sizeof(r), "bytes=%lu-", (unsigned long)from);
      http_->addHeader("Range", r);
    }
    int code = http_->GET();
    if (code != 200 && code != 206) logHttpFailure("[dl] GET", code, *client_, largest_);
    if (code == 200 || code == 206) stream_ = http_->getStreamPtr();
    return code;
  }
  int32_t contentLength() override { return http_ ? (int32_t)http_->getSize() : -1; }
  bool contentRange(DlRange &r) override {
    return http_ && dlParseContentRange(http_->header("Content-Range").c_str(), r);
  }
  int read(uint8_t *buf, int cap) override {
    if (!stream_) return -1;
    int avail = stream_->available();
    if (avail > 0) {
      int n = stream_->read(buf, avail < cap ? avail : cap);
      return n > 0 ? n : 0;
    }
    return http_->connected() ? 0 : -1;
  }
  void end() override {
    stream_ = nullptr;
    if (http_) { http_->end(); delete http_; http_ = nullptr; }
    if (client_) { delete client_; client_ = nullptr; }
  }
  uint32_t nowMs() override { return millis(); }
  void idle() override { delay(2); }
 private:
  WiFiClientSecure *client_ = nullptr;
  HTTPClient *http_ = nullptr;
  NetworkClient *stream_ = nullptr;   // HTTPClient::getStreamPtr() (core 3.x)
  uint32_t largest_ = 0;
};

class PartFileSink : public DlSink {
 public:
  explicit PartFileSink(const char *path) : path_(path) {}
  ~PartFileSink() override { close(); }
  // 3.7.59: opened on the first write (after the server answered), kept open
  // across Range resumes; restart() truncates.
  bool restart() override { close(); size_ = 0; return open(); }
  bool write(const uint8_t *p, int n) override {
    if (!f_ && !open()) { openFailed_ = true; LOGLN("[dl] cannot open .part"); return false; }
    if (f_.write(p, n) != (size_t)n) return false;
    size_ += (uint32_t)n;
    return true;
  }
  uint32_t size() override { return size_; }
  void close() { if (f_) f_.close(); }
  bool openFailed() const { return openFailed_; }
 private:
  bool open() { f_ = SD.open(path_, FILE_WRITE); return (bool)f_; }
  bool openFailed_ = false;
  const char *path_;
  File f_;
  uint32_t size_ = 0;
};

class TrackDlHooks : public DlHooks {
 public:
  TrackDlHooks(const char *trackId, DownloadProgressCb cb, uint64_t *freeBytes, bool *sdFull,
               DownloadAbortFn abortFn, DownloadFreshUrlFn freshFn, void *freshCtx)
      : trackId_(trackId), cb_(cb), freeBytes_(freeBytes), sdFull_(sdFull), abortFn_(abortFn),
        freshFn_(freshFn), freshCtx_(freshCtx) {}
  bool abortRequested() override { return abortFn_ && abortFn_(); }
  bool acceptSize(int32_t total) override {
    LOGF("[dl] %s: %ld bytes\n", trackId_, (long)total);
    // 3.7.20: free-space check before writing anything.
    if (freeBytes_) {
      uint64_t need = (uint64_t)(total > 0 ? total : DL_ASSUMED_BYTES) + SD_FREE_MARGIN_BYTES;
      if (need > *freeBytes_) {
        LOGF("[dl] SD full: %s needs %llu B (+margin), %llu B free -- skipped\n", trackId_,
             (unsigned long long)(need - SD_FREE_MARGIN_BYTES), (unsigned long long)*freeBytes_);
        if (sdFull_) *sdFull_ = true;
        return false;
      }
    }
    return true;
  }
  void progress(uint32_t have, int32_t total) override {
    // 3.7.23: every chunk (the callback throttles the LED and dedupes the
    // OLED percent itself).
    if (cb_) cb_(total > 0 ? (int)((int64_t)have * 100 / total) : -1, have);
  }
  bool freshUrl(char *out, size_t cap) override {
    if (!freshFn_) return false;
    bool ok = freshFn_(trackId_, out, cap, freshCtx_);
    LOGF("[dl] %s: fresh URL %s\n", trackId_, ok ? "received" : "FAILED");
    return ok;
  }
  void note(const char *what, int code, uint32_t have) override {
    LOGF("[dl] %s: %s (http %d) at %lu bytes\n", trackId_, what, code, (unsigned long)have);
  }
  // 3.7.59: the chunk buffer only while a body is read (the TLS
  // session is already up), never across a connect -- see dl_resume.h.
  uint8_t *takeBuffer(int &len) override {
    const uint32_t largest = ESP.getMaxAllocHeap();
    len = DL_CHUNK_BYTES;
    uint8_t *b = (uint8_t *)malloc(len);
    if (!b) { len = DL_CHUNK_MIN_BYTES; b = (uint8_t *)malloc(len); }
    if (!b) len = 0;
    if (!logged_) {
      logged_ = true;
      LOGF("[dl] %s: chunk buffer %d B (largest free block %lu B with the TLS session up)\n", trackId_, len,
           (unsigned long)largest);
    }
    return b;
  }
  void giveBuffer(uint8_t *b) override { free(b); }
 private:
  const char *trackId_;
  DownloadProgressCb cb_;
  uint64_t *freeBytes_;
  bool *sdFull_;
  DownloadAbortFn abortFn_;
  DownloadFreshUrlFn freshFn_;
  void *freshCtx_;
  bool logged_ = false;
};

DownloadStats _dlStats;
char _freshUrl[DL_URL_MAX];   // fresh signed URLs land here (static: not on the loop task's stack)
}  // namespace

const DownloadStats &downloadLastStats() { return _dlStats; }

bool downloadTrack(const char *url, const char *trackId, DownloadProgressCb cb,
                   uint64_t *freeBytes, bool *sdFull, DownloadAbortFn abortFn,
                   DownloadFreshUrlFn freshFn, void *freshCtx) {
  _dlLastAborted = false;
  memset(&_dlStats, 0, sizeof(_dlStats));
  if (!sdReady()) { LOGF("[dl] SD not ready -- skipping %s\n", trackId); return false; }

  String finalPath = trackFilePath(trackId);
  String partPath  = trackPartPath(trackId);
  SD.remove(partPath.c_str());   // clear any stale partial from a prior try
  if (cb) cb(-1, 0);   // "starting download"
  if (abortFn && abortFn()) { _dlLastAborted = true; return false; }   // 3.7.32: nothing started yet

  // 3.7.59: no chunk buffer and no open .part before the TLS
  // connect -- both come after the server answered (dlRun() asks
  // hooks.takeBuffer(); the sink opens the file on the first write), as up to
  // 3.7.52. 3.7.53-3.7.58 malloc'ed 32 KB here and opened the file first.
  PartFileSink sink(partPath.c_str());
  HttpDlTransport transport;
  TrackDlHooks hooks(trackId, cb, freeBytes, sdFull, abortFn, freshFn, freshCtx);
  DlLimits lim = {DL_MAX_RESUMES, DL_MAX_URL_REFRESH, DL_IDLE_TIMEOUT_MS, (uint32_t)DL_MAX_BYTES};
  LOGF("[dl] %s: largest free block %lu B before connecting\n", trackId, (unsigned long)ESP.getMaxAllocHeap());
  DlReport rep = dlRun(url, transport, sink, hooks, lim, nullptr, 0, _freshUrl, sizeof(_freshUrl));
  transport.end();
  sink.close();
  _dlStats.resumes = rep.resumes;
  _dlStats.refreshes = rep.refreshes;
  _dlStats.lastHttp = rep.lastHttp;
  _dlStats.end = (uint8_t)rep.end;

  if (rep.end != DLE_OK) {
    _dlLastAborted = rep.end == DLE_ABORTED;
    LOGF("[dl] %s %s: got %lu/%ld (%s, http %d, %u resume(s), %u fresh URL(s)) -- .part deleted\n",
         rep.end == DLE_ABORTED ? "ABORTED" : "FAILED", trackId, (unsigned long)rep.bytes, (long)rep.total,
         dlEndName(rep.end), rep.lastHttp, rep.resumes, rep.refreshes);
    SD.remove(partPath.c_str());
    if (rep.end == DLE_WRITE && sdFull && freeBytes && !sink.openFailed()) { *sdFull = true; *freeBytes = 0; }   // card filled up mid-file
    return false;
  }

  // Atomic swap: rename fails if the target exists, so drop the old file first
  SD.remove(finalPath.c_str());
  if (!SD.rename(partPath.c_str(), finalPath.c_str())) {
    LOGLN("[dl] rename .part -> .mp3 failed");
    SD.remove(partPath.c_str());
    return false;
  }
  const uint32_t total = rep.bytes;
  if (freeBytes) *freeBytes = *freeBytes > (uint64_t)total ? *freeBytes - total : 0;
  _dlLastBodyMs = rep.bodyMs;
  _dlLastBytes = total;
  LOGF("[dl] OK %s: %lu bytes in %lu ms (%u resume(s), %u fresh URL(s))\n", trackId, (unsigned long)total,
       (unsigned long)_dlLastBodyMs, rep.resumes, rep.refreshes);
  return true;
}

// ── /config/device.json (FW 3.7.24; 3.7.25 physical value) ──────────────────
// The light's local copy of its owner settings that must hold before the
// first sync and offline: the touch sensitivity (the source read at startup);
// brightness/volume/timeouts stay in NVS ("tl") as before. 3.7.25 writes
// {"touchPressDropPct":<pct|null>,...}; a 3.7.24 file ({"touchSensitivity":N})
// is reported as DEVCFG_LEGACY_LEVEL (main.cpp converts and rewrites it).
// Parsing/formatting: device_config.cpp (native-tested).
// Small file, POSIX fds (no 4 KB Arduino File buffer). Written to a temp file
// and renamed, so a power cut mid-write leaves the old file (or the temp).
DevCfgRead sdDeviceConfigRead() {
  DevCfgRead none{DEVCFG_NONE, 0, 0};
  if (!sdReady()) return none;
  char buf[DEVICE_CONFIG_MAX_BYTES + 1];
  int fd = ::open(SD_MOUNT_POINT DEVICE_CONFIG_PATH, O_RDONLY);
  if (fd < 0) {
    fd = ::open(SD_MOUNT_POINT DEVICE_CONFIG_PATH ".tmp", O_RDONLY);   // power cut between remove and rename
    if (fd < 0) return none;
  }
  ssize_t n = ::read(fd, buf, DEVICE_CONFIG_MAX_BYTES);
  ::close(fd);
  if (n <= 0) return none;
  buf[n] = 0;
  return deviceConfigParse(buf, (size_t)n);
}

bool sdDeviceConfigWrite(uint16_t pressDropX10, const TouchInputCfg &input, bool rot180, bool amp13) {
  if (!sdReady()) return false;
  if (!SD.exists(DEVICE_CONFIG_DIR)) SD.mkdir(DEVICE_CONFIG_DIR);
  char buf[DEVICE_CONFIG_MAX_BYTES];
  int len = deviceConfigFormatAmp(buf, sizeof(buf), pressDropX10, input, rot180, amp13, FW_VERSION,
                                  (unsigned long)time(nullptr));   // 3.7.40: + screenRotation; 3.7.55: + ampGainDb
  if (len <= 0) return false;
  int fd = ::open(SD_MOUNT_POINT DEVICE_CONFIG_PATH ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return false;
  bool ok = ::write(fd, buf, len) == len;
  fsync(fd);
  ::close(fd);
  if (!ok) return false;
  SD.remove(DEVICE_CONFIG_PATH);
  return SD.rename(DEVICE_CONFIG_PATH ".tmp", DEVICE_CONFIG_PATH);
}
