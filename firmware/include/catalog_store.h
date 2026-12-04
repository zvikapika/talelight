#pragma once
// catalog_store -- SD-backed tale catalog with O(1) RAM (FW 3.7.20).
//
// Up to 3.7.19 the whole catalog lived in RAM (TrackMeta _tracks[64], ~9 KB
// static) and on SD as one catalog.json that had to be parsed whole into a
// 16 KB ArduinoJson document -- a hard 64-tale limit, and RAM that grew with
// the number of tales on a board with no PSRAM where TLS needs ~40-50 KB of
// contiguous heap.
//
// 3.7.20 keeps everything on the SD card and only small fixed buffers in RAM:
//
//   /messages/cat/rec.bin  64 B header + one 192 B record per tale ("slot").
//                          Freed slots go on a free list and are reused.
//   /messages/cat/idx.bin  open-addressing hash table trackId -> slot
//                          (u32 buckets: slot+1 | 16-bit hash tag << 16).
//   /messages/cat/ord.bin  8 B header + u16 slot per VISIBLE tale (has a file,
//                          not failed), in list order: pinned first, then
//                          signed playOrder ascending (new arrivals carry
//                          -sentAt, so newest first), then sentAt. The browse
//                          screen reads row k as ord[k] -> rec[slot].
//
// RAM: a 5000-bit "seen this sync" bitmap (625 B), a 3 KB sort scratch buffer
// and a few records' worth of locals -- independent of the number of tales.
// The ordering is rebuilt with an external merge sort (sorted runs of 128
// keys on SD, then a k-way merge), single moves use binary search + an
// in-place shift of ord.bin.
//
// This file is platform-neutral (no Arduino): the SD card is reached through
// the CatIo interface, so the native unit tests run the exact same code on
// the host against plain files.
#include <stdint.h>
#include <stddef.h>

#define CAT_MAX_TALES   5000   // safety ceiling only (u16 slots); logged when reached
#define CAT_ID_LEN      48
// 3.7.52: 96 -> 112 (111 bytes of UTF-8: ~55 Greek/Cyrillic letters instead
// of 47). The record keeps its 192 B: the label took over the 16 reserved
// bytes that followed it, which every older firmware wrote as zeros, so old
// records read unchanged. Older firmware reading a 3.7.52 record stops at
// its own 95 bytes (toMeta/cpyz), so a rollback is safe too.
#define CAT_LABEL_LEN   112
#define CAT_MIRROR_MAX  64     // entries in the 3.7.19-compatible catalog.json mirror
#define CAT_PATH_MAX    160

struct TrackMeta {
  char     trackId[CAT_ID_LEN];
  char     label[CAT_LABEL_LEN];
  uint64_t sentAt;          // epoch ms (server creation time)
  int64_t  playOrder;       // SIGNED (new arrivals: -sentAt -> sort first)
  float    durationSec;
  uint32_t resumePosSec;    // where playback last stopped (0 = beginning)
  bool     fullyPlayed;     // reached end of file at least once
  bool     reportedPlayed;  // last played-state the server was told about
  bool     pinned;          // pinned tales sort to the top
  bool     reportedPinned;  // last pinned-state the server was told about
  bool     failed;          // download failed -- hidden, retried on next sync
  bool     hasFile;         // the .mp3 is on the card (cached; no SD.exists per row)
};

// ── Platform I/O ────────────────────────────────────────────────────────────
// A handful of fixed handles (no per-open heap objects on our side).
enum CatHandle : uint8_t { CH_REC = 0, CH_IDX, CH_ORD, CH_TMP, CH_AUX, CH_PEND, CH_COUNT };
enum CatMode : uint8_t {
  CM_READ  = 0,   // read only, must exist
  CM_RW    = 1,   // read/write, must exist
  CM_TRUNC = 2,   // read/write, created or truncated to 0
};

class CatIo {
 public:
  virtual ~CatIo() {}
  virtual bool     open(uint8_t h, const char *path, uint8_t mode) = 0;
  virtual void     close(uint8_t h) = 0;
  virtual bool     isOpen(uint8_t h) = 0;
  // Exactly n bytes at off, or false. writeAt at off == size() appends.
  virtual bool     readAt(uint8_t h, uint32_t off, void *buf, uint32_t n) = 0;
  virtual bool     writeAt(uint8_t h, uint32_t off, const void *buf, uint32_t n) = 0;
  virtual uint32_t size(uint8_t h) = 0;
  virtual void     flush(uint8_t h) = 0;
  virtual bool     exists(const char *path) = 0;
  virtual bool     remove(const char *path) = 0;
  virtual bool     rename(const char *from, const char *to) = 0;
  virtual bool     mkdir(const char *path) = 0;
};

// Operation counters (for the bench / native tests).
struct CatStats {
  uint32_t reads, writes, bytesRead, bytesWritten;
};
extern CatStats catStats;

// ── Lifecycle ───────────────────────────────────────────────────────────────
// baseDir = the tale directory (SD_MSG_DIR, "/messages"); the catalog lives in
// baseDir/cat/. Opens (or creates) the files, repairs a missing/dirty index or
// order from rec.bin. Returns false only if the card can't be written.
bool catBegin(CatIo *io, const char *baseDir);
void catEnd();                 // close all handles (tests / remount)
bool catReady();
void catFlush();               // flush open handles

int  catCount();               // live tales (incl. hidden ones)
int  catViewCount();           // visible tales (= rows on the browse screen)
int  catSlotCount();           // allocated slots (live + free)
bool catCeilingHit();          // an add was refused at CAT_MAX_TALES since boot

// ── Access ──────────────────────────────────────────────────────────────────
int  catFind(const char *trackId);                // slot or -1
bool catGet(int slot, TrackMeta &out);
// Writes the record. If the sort key (pinned/playOrder/sentAt) or visibility
// changed, the tale is moved in / added to / removed from ord.bin.
bool catPut(int slot, const TrackMeta &m);
int  catAdd(const TrackMeta &m);                  // slot, or -1 (full / duplicate id)
bool catRemove(int slot, bool deleteFile);        // drops record + index (+ .mp3)

int  catViewSlot(int pos);                        // ord[pos] -> slot, -1 if out of range
int  catViewPosOf(int slot);                      // linear scan of ord.bin, -1 if absent

// Iterate live slots in slot order: slot = -1 to start; false at the end.
bool catNextLive(int &slot, TrackMeta &out);

void catTrackPath(const char *trackId, char *out, size_t n);   // baseDir/<id>.mp3

// 3.7.52: strlcpy() that never splits a UTF-8 character (labels): copies at
// most n - 1 bytes, cut at a character boundary. Returns the bytes copied.
size_t catCopyUtf8(char *dst, const char *src, size_t n);

// Rebuild ord.bin from rec.bin (external merge sort). Also used for repair.
bool catRebuildOrder();
// Rebuild idx.bin from rec.bin (also grows the table).
bool catRebuildIndex();

// ── Sync session ────────────────────────────────────────────────────────────
// Server tale as parsed from deviceState.
struct SrvTrack {
  const char *trackId;
  const char *label;
  const char *fileUrl;
  uint64_t    sentAt;
  int64_t     playOrder;
  float       durationSec;
  bool        pinned;
};
enum UpsertResult : uint8_t {
  UP_IGNORED = 0,   // no trackId / no fileUrl (a stub) -- not counted as present
  UP_UNCHANGED,
  UP_UPDATED,
  UP_ADDED,
  UP_DUPLICATE,     // same trackId again in this response: metadata re-applied only
  UP_FULL,          // CAT_MAX_TALES reached -- skipped
  UP_ERROR,
};
struct CatSyncStats {
  uint16_t srvTracks, added, updated, unchanged, duplicates, ignored, full;
  uint16_t pruned, pending;
};
extern CatSyncStats catSyncStats;

void         catSyncBegin();                       // clears the seen bitmap + pending list
UpsertResult catSyncUpsert(const SrvTrack &t);     // merge rules of 3.7.19's poll loop
// After a COMPLETE, well-formed deviceState (never on a malformed one):
// removes every live tale the server didn't list, then rebuilds the order.
int          catSyncPrune();
// After a malformed/partial response: no prune; re-sorts if keys changed.
void         catSyncAbort();
// Pending downloads (tales that need their file), in server order.
bool         catPendingOpen();
bool         catPendingNext(int &slot, char *url, size_t urlCap);   // false at end
void         catPendingClose();
// Record a download outcome: sets hasFile/failed and inserts into the view.
void         catSetFileState(int slot, bool hasFile, bool failed);

// ── Rollback mirror (3.7.19-compatible /messages/catalog.json) ──────────────
// The first CAT_MIRROR_MAX tales in list order (visible first, then hidden),
// in exactly 3.7.19's catalog.json shape plus a leading "mirror" generation
// key so 3.7.20 can tell its own mirror from a file rewritten by 3.7.19 after
// a rollback. Written via a .tmp + rename.
bool     catWriteMirror(const char *jsonPath);
bool     catMirrorDirty();
void     catMarkDirty();
uint32_t catMirrorGen();
// True if jsonPath starts with our {"mirror":<gen> and gen matches rec.bin.
bool     catMirrorIsCurrent(const char *jsonPath);

// Import/merge one tale from an old (3.7.19) catalog.json entry: existing
// slot -> its device state is overwritten from the JSON; new -> added with
// hasFile = file exists. Returns slot or -1.
int      catImportEntry(const TrackMeta &m);

// ── Bench (console) ─────────────────────────────────────────────────────────
// Fabricated tales: ids "~fab-NNNNN" (never a Firebase push id), hasFile set
// so they show in the list. Sync never prunes them; catUnfabricate() does.
int  catFabricate(int n);
int  catUnfabricate();
bool catIsFabricated(const char *trackId);
