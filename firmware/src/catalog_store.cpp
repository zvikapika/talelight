// catalog_store.cpp -- see catalog_store.h for the design.
#include "catalog_store.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

CatStats     catStats;
CatSyncStats catSyncStats;

// ── On-card formats (little-endian, natural alignment; ESP32 and the native
//    test host agree on both) ───────────────────────────────────────────────
static const uint32_t REC_HDR  = 64;
static const uint32_t REC_SIZE = 192;
static const uint32_t IDX_HDR  = 16;
static const uint32_t ORD_HDR  = 8;
static const uint8_t  REC_USED = 0xA5;
static const uint32_t IDX_TOMB = 0xFFFFFFFFu;
static const uint32_t IDX_MIN_CAP = 256;

enum : uint8_t {
  F_PLAYED = 1, F_REP_PLAYED = 2, F_PINNED = 4, F_REP_PINNED = 8, F_FAILED = 16, F_HASFILE = 32,
};

struct CatRec {
  uint8_t  used;          // REC_USED = live
  uint8_t  flags;         // F_*
  uint16_t rsv0;
  uint32_t resumePosSec;
  float    durationSec;
  uint32_t nextFree;      // free list link (slot+1, 0 = end) while free
  uint64_t sentAt;
  int64_t  playOrder;
  // ---- 32-byte "prefix": everything the sort needs ----
  char     trackId[CAT_ID_LEN];
  char     label[CAT_LABEL_LEN];   // 3.7.52: 112 B (was 96 + 16 reserved, always 0)
};
static_assert(sizeof(CatRec) == REC_SIZE, "record must stay 192 bytes");
static const uint32_t REC_PREFIX = 32;
static const uint32_t REC_PREFIX_ID = REC_PREFIX + CAT_ID_LEN;   // prefix + trackId

struct RecHdr {
  char     magic[4];      // "TLC2"
  uint16_t version;       // 1
  uint16_t recSize;       // 192
  uint32_t slots;         // allocated slots (live + free)
  uint32_t live;
  uint32_t freeHead;      // slot+1, 0 = none
  uint32_t mirrorGen;     // generation written into the catalog.json mirror
  uint32_t rsv[10];
};
static_assert(sizeof(RecHdr) == REC_HDR, "rec header 64 bytes");

struct IdxHdr {
  char     magic[4];      // "TLH1"
  uint32_t cap;           // buckets, power of two
  uint32_t used;
  uint32_t tombs;
};
static_assert(sizeof(IdxHdr) == IDX_HDR, "idx header 16 bytes");

struct OrdHdr {
  char     magic[4];      // "TLO1"
  uint16_t count;
  uint8_t  dirty;         // set around in-place shifts; dirty at boot -> rebuild
  uint8_t  rsv;
};
static_assert(sizeof(OrdHdr) == ORD_HDR, "ord header 8 bytes");

struct SortKey {
  int64_t  ord;
  uint64_t sentAt;
  uint16_t slot;
  uint8_t  pinned;
  uint8_t  pad[5];
};
static_assert(sizeof(SortKey) == 24, "sort key 24 bytes");

// ── State (all fixed-size) ──────────────────────────────────────────────────
static CatIo   *_io = nullptr;
static bool     _ready = false;
static char     _base[96];
static char     _dir[104];
static RecHdr   _rh;
static IdxHdr   _ih;
static OrdHdr   _oh;
static uint8_t  _seen[(CAT_MAX_TALES + 7) / 8];
static bool     _ceiling = false;
static bool     _mirrorDirty = false;
static bool     _orderDirty = false;
static bool     _bulk = false;        // fabricate: skip per-add ord inserts
static uint32_t _pendW = 0, _pendR = 0;
static bool     _pendOpen = false;

// Shared scratch: sort chunk / copy buffers. Never used re-entrantly.
alignas(8) static uint8_t _work[3072];
#define SORT_K   ((uint32_t)(sizeof(_work) / sizeof(SortKey)))           // 128 keys
#define MAX_RUNS ((CAT_MAX_TALES + SORT_K - 1) / SORT_K + 1)
struct RunCur { SortKey k; uint32_t pos, end; };
static RunCur _runs[MAX_RUNS];

// ── Small helpers ───────────────────────────────────────────────────────────
static void cpyz(char *dst, const char *src, size_t n) {
  if (!n) return;
  size_t i = 0;
  if (src) for (; i + 1 < n && src[i]; i++) dst[i] = src[i];
  dst[i] = '\0';
}
// 3.7.52: cut a label at a UTF-8 character boundary (src[i] is the first byte
// left out; if it continues a sequence, drop that sequence's leading bytes).
size_t catCopyUtf8(char *dst, const char *src, size_t n) {
  if (!n) return 0;
  size_t i = 0;
  if (src) {
    for (; i + 1 < n && src[i]; i++) dst[i] = src[i];
    if (src[i]) while (i > 0 && ((uint8_t)src[i] & 0xC0) == 0x80) i--;
  }
  dst[i] = '\0';
  return i;
}
static void catPath(char *out, const char *name) { snprintf(out, CAT_PATH_MAX, "%s/%s", _dir, name); }

static bool rd(uint8_t h, uint32_t off, void *b, uint32_t n) {
  catStats.reads++; catStats.bytesRead += n;
  return _io->readAt(h, off, b, n);
}
static bool wr(uint8_t h, uint32_t off, const void *b, uint32_t n) {
  catStats.writes++; catStats.bytesWritten += n;
  return _io->writeAt(h, off, b, n);
}

static inline bool seenGet(int s) { return s >= 0 && s < CAT_MAX_TALES && (_seen[s >> 3] & (1 << (s & 7))); }
static inline void seenSet(int s) { if (s >= 0 && s < CAT_MAX_TALES) _seen[s >> 3] |= (uint8_t)(1 << (s & 7)); }

static inline bool recVisible(const CatRec &r) {
  return r.used == REC_USED && (r.flags & F_HASFILE) && !(r.flags & F_FAILED);
}
static inline uint32_t recOff(int s) { return REC_HDR + (uint32_t)s * REC_SIZE; }
static bool recRead(int s, CatRec &r)       { return rd(CH_REC, recOff(s), &r, REC_SIZE); }
static bool recReadPrefix(int s, CatRec &r) { return rd(CH_REC, recOff(s), &r, REC_PREFIX); }
static bool recReadPrefixId(int s, CatRec &r) { return rd(CH_REC, recOff(s), &r, REC_PREFIX_ID); }
static bool recWrite(int s, const CatRec &r) { return wr(CH_REC, recOff(s), &r, REC_SIZE); }
static bool rhWrite() { return wr(CH_REC, 0, &_rh, sizeof(_rh)); }
static bool ihWrite(uint8_t h, const IdxHdr &ih) { return wr(h, 0, &ih, sizeof(ih)); }
static bool ohWrite() { return wr(CH_ORD, 0, &_oh, sizeof(_oh)); }

static SortKey keyOf(const CatRec &r, int s) {
  SortKey k;
  memset(&k, 0, sizeof(k));
  k.ord = r.playOrder; k.sentAt = r.sentAt; k.slot = (uint16_t)s;
  k.pinned = (r.flags & F_PINNED) ? 1 : 0;
  return k;
}
// List order: pinned zone first, then signed playOrder ascending, then sentAt
// (same as 3.7.19's _comesBefore), slot as the final tie-break (total order).
static inline bool keyLess(const SortKey &a, const SortKey &b) {
  if (a.pinned != b.pinned) return a.pinned > b.pinned;
  if (a.ord != b.ord) return a.ord < b.ord;
  if (a.sentAt != b.sentAt) return a.sentAt < b.sentAt;
  return a.slot < b.slot;
}
static int keyCmp(const void *a, const void *b) {
  const SortKey &x = *(const SortKey *)a, &y = *(const SortKey *)b;
  return keyLess(x, y) ? -1 : (keyLess(y, x) ? 1 : 0);
}

static void toMeta(const CatRec &r, TrackMeta &m) {
  memset(&m, 0, sizeof(m));
  cpyz(m.trackId, r.trackId, sizeof(m.trackId));
  cpyz(m.label, r.label, sizeof(m.label));
  m.sentAt = r.sentAt; m.playOrder = r.playOrder;
  m.durationSec = r.durationSec; m.resumePosSec = r.resumePosSec;
  m.fullyPlayed    = r.flags & F_PLAYED;
  m.reportedPlayed = r.flags & F_REP_PLAYED;
  m.pinned         = r.flags & F_PINNED;
  m.reportedPinned = r.flags & F_REP_PINNED;
  m.failed         = r.flags & F_FAILED;
  m.hasFile        = r.flags & F_HASFILE;
}
static void fromMeta(const TrackMeta &m, CatRec &r) {
  r.used = REC_USED;
  cpyz(r.trackId, m.trackId, sizeof(r.trackId));
  // pad the rest of the id with zeros so idx compares see a clean string
  size_t l = strlen(r.trackId);
  memset(r.trackId + l, 0, sizeof(r.trackId) - l);
  cpyz(r.label, m.label, sizeof(r.label));
  r.sentAt = m.sentAt; r.playOrder = m.playOrder;
  r.durationSec = m.durationSec; r.resumePosSec = m.resumePosSec;
  r.flags = (m.fullyPlayed ? F_PLAYED : 0) | (m.reportedPlayed ? F_REP_PLAYED : 0) |
            (m.pinned ? F_PINNED : 0) | (m.reportedPinned ? F_REP_PINNED : 0) |
            (m.failed ? F_FAILED : 0) | (m.hasFile ? F_HASFILE : 0);
}

static uint32_t fnv(const char *s) {
  uint32_t h = 2166136261u;
  while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return h;
}

void catTrackPath(const char *trackId, char *out, size_t n) {
  snprintf(out, n, "%s/%s.mp3", _base, trackId);
}

bool catIsFabricated(const char *id) { return id && strncmp(id, "~fab-", 5) == 0; }

// ── Hash index ──────────────────────────────────────────────────────────────
static inline uint32_t bOff(uint32_t i) { return IDX_HDR + i * 4; }

static int idxLookup(const char *id, uint32_t *posOut) {
  if (!_ih.cap || !_io->isOpen(CH_IDX)) return -1;
  uint32_t h = fnv(id), mask = _ih.cap - 1, i = h & mask;
  uint16_t tag = (uint16_t)(h >> 16);
  for (uint32_t n = 0; n < _ih.cap; n++) {
    uint32_t b;
    if (!rd(CH_IDX, bOff(i), &b, 4)) return -1;
    if (b == 0) return -1;
    if (b != IDX_TOMB && (uint16_t)(b >> 16) == tag) {
      int s = (int)(b & 0xFFFF) - 1;
      char idb[CAT_ID_LEN];
      if (s >= 0 && (uint32_t)s < _rh.slots &&
          rd(CH_REC, recOff(s) + REC_PREFIX, idb, CAT_ID_LEN) &&
          strncmp(idb, id, CAT_ID_LEN) == 0) {
        if (posOut) *posOut = i;
        return s;
      }
    }
    i = (i + 1) & mask;
  }
  return -1;
}

static bool idxInsertRaw(uint8_t h, IdxHdr &ih, const char *id, int slot) {
  uint32_t hv = fnv(id), mask = ih.cap - 1, i = hv & mask;
  uint32_t nb = (uint32_t)(slot + 1) | ((hv >> 16) << 16);
  for (uint32_t n = 0; n < ih.cap; n++) {
    uint32_t b;
    if (!rd(h, bOff(i), &b, 4)) return false;
    if (b == 0 || b == IDX_TOMB) {
      if (!wr(h, bOff(i), &nb, 4)) return false;
      ih.used++;
      if (b == IDX_TOMB) ih.tombs--;
      return true;
    }
    i = (i + 1) & mask;
  }
  return false;
}

static uint32_t idxCapFor(uint32_t live) {
  uint32_t cap = IDX_MIN_CAP;
  while (cap < (live + 1) * 3) cap <<= 1;   // load factor <= 1/3 after a rebuild
  return cap;
}

// Rebuild idx.bin from rec.bin into a fresh table (sized for the live count).
bool catRebuildIndex() {
  char p[CAT_PATH_MAX], t[CAT_PATH_MAX];
  catPath(p, "idx.bin"); catPath(t, "idx.tmp");
  IdxHdr ih;
  memcpy(ih.magic, "TLH1", 4);
  ih.cap = idxCapFor(_rh.live); ih.used = 0; ih.tombs = 0;
  if (!_io->open(CH_TMP, t, CM_TRUNC)) return false;
  bool ok = ihWrite(CH_TMP, ih);
  memset(_work, 0, sizeof(_work));
  for (uint32_t off = 0; ok && off < ih.cap * 4; off += sizeof(_work)) {
    uint32_t n = ih.cap * 4 - off;
    if (n > sizeof(_work)) n = sizeof(_work);
    ok = wr(CH_TMP, IDX_HDR + off, _work, n);
  }
  CatRec r;
  for (uint32_t s = 0; ok && s < _rh.slots; s++) {
    if (!recReadPrefixId((int)s, r)) { ok = false; break; }
    if (r.used != REC_USED) continue;
    char id[CAT_ID_LEN];
    cpyz(id, r.trackId, sizeof(id));
    ok = idxInsertRaw(CH_TMP, ih, id, (int)s);
  }
  if (ok) ok = ihWrite(CH_TMP, ih);
  _io->close(CH_TMP);
  if (!ok) { _io->remove(t); return false; }
  _io->close(CH_IDX);
  _io->remove(p);
  if (!_io->rename(t, p)) return false;
  if (!_io->open(CH_IDX, p, CM_RW)) return false;
  _ih = ih;
  return true;
}

static bool idxInsert(const char *id, int slot) {
  if ((_ih.used + _ih.tombs + 1) * 10 > _ih.cap * 7) {
    if (!catRebuildIndex()) return false;      // grows / drops tombstones
    // the rebuilt table already contains every live record, incl. this one
    // if its record was written first -- which catAdd does.
    return true;
  }
  if (!idxInsertRaw(CH_IDX, _ih, id, slot)) return false;
  return ihWrite(CH_IDX, _ih);
}

static void idxRemove(const char *id) {
  uint32_t pos;
  if (idxLookup(id, &pos) < 0) return;
  uint32_t t = IDX_TOMB;
  wr(CH_IDX, bOff(pos), &t, 4);
  _ih.used--; _ih.tombs++;
  ihWrite(CH_IDX, _ih);
}

int catFind(const char *trackId) {
  if (!_ready || !trackId || !trackId[0]) return -1;
  return idxLookup(trackId, nullptr);
}

// ── Order (ord.bin) ─────────────────────────────────────────────────────────
static int ordAt(uint32_t pos) {
  uint16_t s;
  if (!rd(CH_ORD, ORD_HDR + pos * 2, &s, 2)) return -1;
  return s;
}

// First position whose key is not less than k (binary search, log2 N reads).
static uint32_t ordLowerBound(const SortKey &k) {
  uint32_t lo = 0, hi = _oh.count;
  CatRec r;
  while (lo < hi) {
    uint32_t mid = (lo + hi) / 2;
    int s = ordAt(mid);
    if (s < 0 || !recReadPrefix(s, r)) return lo;
    if (keyLess(keyOf(r, s), k)) lo = mid + 1; else hi = mid;
  }
  return lo;
}

static bool ordInsertAt(uint32_t pos, uint16_t slot) {
  _oh.dirty = 1; ohWrite();
  uint16_t *buf = (uint16_t *)_work;
  const uint32_t CH = sizeof(_work) / 2;
  uint32_t end = _oh.count;
  while (end > pos) {
    uint32_t n = end - pos; if (n > CH) n = CH;
    uint32_t start = end - n;
    if (!rd(CH_ORD, ORD_HDR + start * 2, buf, n * 2)) return false;
    if (!wr(CH_ORD, ORD_HDR + (start + 1) * 2, buf, n * 2)) return false;
    end = start;
  }
  if (!wr(CH_ORD, ORD_HDR + pos * 2, &slot, 2)) return false;
  _oh.count++; _oh.dirty = 0;
  return ohWrite();
}

static bool ordRemoveAt(uint32_t pos) {
  _oh.dirty = 1; ohWrite();
  uint16_t *buf = (uint16_t *)_work;
  const uint32_t CH = sizeof(_work) / 2;
  for (uint32_t from = pos + 1; from < _oh.count;) {
    uint32_t n = _oh.count - from; if (n > CH) n = CH;
    if (!rd(CH_ORD, ORD_HDR + from * 2, buf, n * 2)) return false;
    if (!wr(CH_ORD, ORD_HDR + (from - 1) * 2, buf, n * 2)) return false;
    from += n;
  }
  _oh.count--; _oh.dirty = 0;
  return ohWrite();
}

int catViewPosOf(int slot) {
  if (!_ready || slot < 0) return -1;
  uint16_t *buf = (uint16_t *)_work;
  const uint32_t CH = sizeof(_work) / 2;
  for (uint32_t p = 0; p < _oh.count;) {
    uint32_t n = _oh.count - p; if (n > CH) n = CH;
    if (!rd(CH_ORD, ORD_HDR + p * 2, buf, n * 2)) return -1;
    for (uint32_t i = 0; i < n; i++) if (buf[i] == (uint16_t)slot) return (int)(p + i);
    p += n;
  }
  return -1;
}

static bool ordInsertSlot(int slot, const CatRec &r) {
  return ordInsertAt(ordLowerBound(keyOf(r, slot)), (uint16_t)slot);
}
static bool ordRemoveSlot(int slot) {
  int pos = catViewPosOf(slot);
  return pos < 0 ? true : ordRemoveAt((uint32_t)pos);
}

int catViewSlot(int pos) {
  if (!_ready || pos < 0 || (uint32_t)pos >= _oh.count) return -1;
  return ordAt((uint32_t)pos);
}

// ── External merge sort -> ord.bin ──────────────────────────────────────────
// Keys are collected into _work (SORT_K at a time); a full chunk is sorted and
// appended to runs.tmp. finish() k-way merges the runs into ord.tmp and swaps
// it in. With <= SORT_K keys no run file is written at all.
namespace {
struct Sorter {
  uint32_t n = 0, runs = 0, total = 0;
  bool ok = true;
  char runsPath[CAT_PATH_MAX];
  SortKey *keys() { return (SortKey *)_work; }

  void begin() { catPath(runsPath, "runs.tmp"); n = runs = total = 0; ok = true; }
  void flushRun() {
    if (!n) return;
    qsort(keys(), n, sizeof(SortKey), keyCmp);
    if (runs == 0 && !_io->open(CH_AUX, runsPath, CM_TRUNC)) { ok = false; n = 0; return; }
    if (!wr(CH_AUX, runs * SORT_K * sizeof(SortKey), keys(), n * sizeof(SortKey))) ok = false;
    runs++; total += n; n = 0;
  }
  void add(const SortKey &k) {
    if (!ok) return;
    keys()[n++] = k;
    if (n == SORT_K) flushRun();
  }
  bool finish() {
    char op[CAT_PATH_MAX], ot[CAT_PATH_MAX];
    catPath(op, "ord.bin"); catPath(ot, "ord.tmp");
    if (!ok) { if (runs) { _io->close(CH_AUX); _io->remove(runsPath); } return false; }
    if (!_io->open(CH_TMP, ot, CM_TRUNC)) return false;
    OrdHdr oh; memcpy(oh.magic, "TLO1", 4); oh.count = 0; oh.dirty = 0; oh.rsv = 0;
    bool good = wr(CH_TMP, 0, &oh, sizeof(oh));
    uint32_t outN = 0;
    if (runs == 0) {
      // Everything fit in one chunk: sort in place, write slots straight out.
      qsort(keys(), n, sizeof(SortKey), keyCmp);
      // Compact the slots to the front of _work in place: out[i] (bytes
      // 2i..2i+1) only ever overwrites keys already consumed (24*j, j < i),
      // and key 0's slot is read before out[0] is written.
      for (uint32_t i = 0; i < n; i++) {
        uint16_t s16;
        memcpy(&s16, _work + i * sizeof(SortKey) + offsetof(SortKey, slot), 2);
        memcpy(_work + i * 2, &s16, 2);
      }
      uint16_t *out = (uint16_t *)_work;
      if (good && n) good = wr(CH_TMP, ORD_HDR, out, n * 2);
      outN = n;
    } else {
      flushRun();
      good = good && ok;
      uint32_t nr = runs;
      for (uint32_t i = 0; good && i < nr; i++) {
        _runs[i].pos = i * SORT_K;
        _runs[i].end = _runs[i].pos + SORT_K;
        if (_runs[i].end > total) _runs[i].end = total;
        good = rd(CH_AUX, _runs[i].pos * sizeof(SortKey), &_runs[i].k, sizeof(SortKey));
      }
      uint16_t *out = (uint16_t *)_work;   // run buffers are on SD now
      const uint32_t OUTCAP = sizeof(_work) / 2;
      uint32_t outFill = 0;
      while (good) {
        int best = -1;
        for (uint32_t i = 0; i < nr; i++) {
          if (_runs[i].pos >= _runs[i].end) continue;
          if (best < 0 || keyLess(_runs[i].k, _runs[best].k)) best = (int)i;
        }
        if (best < 0) break;
        out[outFill++] = _runs[best].k.slot;
        if (++_runs[best].pos < _runs[best].end)
          good = rd(CH_AUX, _runs[best].pos * sizeof(SortKey), &_runs[best].k, sizeof(SortKey));
        if (outFill == OUTCAP) {
          good = good && wr(CH_TMP, ORD_HDR + outN * 2, out, outFill * 2);
          outN += outFill; outFill = 0;
        }
      }
      if (good && outFill) { good = wr(CH_TMP, ORD_HDR + outN * 2, out, outFill * 2); outN += outFill; }
      _io->close(CH_AUX);
      _io->remove(runsPath);
    }
    oh.count = (uint16_t)outN;
    good = good && wr(CH_TMP, 0, &oh, sizeof(oh));
    _io->close(CH_TMP);
    if (!good) { _io->remove(ot); return false; }
    _io->close(CH_ORD);
    _io->remove(op);
    if (!_io->rename(ot, op)) return false;
    if (!_io->open(CH_ORD, op, CM_RW)) return false;
    _oh = oh;
    _orderDirty = false;
    return true;
  }
};
}  // namespace

bool catRebuildOrder() {
  Sorter so; so.begin();
  CatRec r;
  for (uint32_t s = 0; s < _rh.slots; s++) {
    if (!recReadPrefix((int)s, r)) return false;
    if (recVisible(r)) so.add(keyOf(r, (int)s));
  }
  return so.finish();
}

// ── Record add / remove ─────────────────────────────────────────────────────
static int addInternal(const TrackMeta &m) {
  if (_rh.live >= CAT_MAX_TALES) { _ceiling = true; return -1; }
  int s;
  CatRec r;
  if (_rh.freeHead) {
    s = (int)_rh.freeHead - 1;
    if (!recReadPrefix(s, r)) return -1;
    _rh.freeHead = r.nextFree;
  } else {
    s = (int)_rh.slots++;
  }
  memset(&r, 0, sizeof(r));
  fromMeta(m, r);
  if (!recWrite(s, r)) return -1;
  _rh.live++;
  rhWrite();
  if (!idxInsert(r.trackId, s)) { /* index rebuilt lazily at next boot */ }
  if (!_bulk && recVisible(r)) ordInsertSlot(s, r);
  _mirrorDirty = true;
  return s;
}

static bool removeInternal(int s, bool deleteFile, bool updateOrd) {
  CatRec r;
  if (s < 0 || (uint32_t)s >= _rh.slots || !recRead(s, r) || r.used != REC_USED) return false;
  char id[CAT_ID_LEN];
  cpyz(id, r.trackId, sizeof(id));
  if (deleteFile) {
    char p[CAT_PATH_MAX];
    catTrackPath(id, p, sizeof(p));
    _io->remove(p);
  }
  if (updateOrd && recVisible(r)) ordRemoveSlot(s);
  idxRemove(id);
  memset(&r, 0, sizeof(r));
  r.nextFree = _rh.freeHead;
  recWrite(s, r);
  _rh.freeHead = (uint32_t)s + 1;
  _rh.live--;
  rhWrite();
  _mirrorDirty = true;
  return true;
}

int catAdd(const TrackMeta &m) {
  if (!_ready || !m.trackId[0] || catFind(m.trackId) >= 0) return -1;
  return addInternal(m);
}

bool catRemove(int slot, bool deleteFile) {
  if (!_ready) return false;
  return removeInternal(slot, deleteFile, true);
}

bool catGet(int slot, TrackMeta &out) {
  CatRec r;
  if (!_ready || slot < 0 || (uint32_t)slot >= _rh.slots || !recRead(slot, r) || r.used != REC_USED) return false;
  toMeta(r, out);
  return true;
}

bool catPut(int slot, const TrackMeta &m) {
  CatRec old, r;
  if (!_ready || slot < 0 || (uint32_t)slot >= _rh.slots || !recRead(slot, old) || old.used != REC_USED) return false;
  r = old;
  fromMeta(m, r);
  r.nextFree = 0;
  if (memcmp(&r, &old, sizeof(r)) == 0) return true;
  if (!recWrite(slot, r)) return false;
  _mirrorDirty = true;
  bool wasVis = recVisible(old), isVis = recVisible(r);
  SortKey ko = keyOf(old, slot), kn = keyOf(r, slot);
  bool keyChanged = keyCmp(&ko, &kn) != 0;
  if (wasVis && (!isVis || keyChanged)) ordRemoveSlot(slot);
  if (isVis && (!wasVis || keyChanged)) ordInsertSlot(slot, r);
  return true;
}

bool catNextLive(int &slot, TrackMeta &out) {
  if (!_ready) return false;
  CatRec r;
  for (uint32_t s = (uint32_t)(slot + 1); s < _rh.slots; s++) {
    if (!recRead((int)s, r)) return false;
    if (r.used == REC_USED) { toMeta(r, out); slot = (int)s; return true; }
  }
  return false;
}

// ── Lifecycle ───────────────────────────────────────────────────────────────
static bool createRec(const char *p) {
  if (!_io->open(CH_REC, p, CM_TRUNC)) return false;
  memset(&_rh, 0, sizeof(_rh));
  memcpy(_rh.magic, "TLC2", 4);
  _rh.version = 1; _rh.recSize = REC_SIZE;
  return rhWrite();
}

bool catBegin(CatIo *io, const char *baseDir) {
  _io = io;
  _ready = false;
  if (!baseDir || strlen(baseDir) + 8 >= sizeof(_base)) return false;
  cpyz(_base, baseDir, sizeof(_base));
  snprintf(_dir, sizeof(_dir), "%s/cat", _base);
  if (!_io->exists(_dir)) _io->mkdir(_dir);
  memset(_seen, 0, sizeof(_seen));
  _ceiling = _mirrorDirty = _orderDirty = _bulk = false;

  char rp[CAT_PATH_MAX], ip[CAT_PATH_MAX], op[CAT_PATH_MAX], tp[CAT_PATH_MAX];
  catPath(rp, "rec.bin"); catPath(ip, "idx.bin"); catPath(op, "ord.bin");
  // Finish a swap that a power cut interrupted between remove and rename.
  catPath(tp, "ord.tmp"); if (!_io->exists(op) && _io->exists(tp)) _io->rename(tp, op);
  catPath(tp, "idx.tmp"); if (!_io->exists(ip) && _io->exists(tp)) _io->rename(tp, ip);

  // rec.bin
  bool recOk = false;
  if (_io->exists(rp) && _io->open(CH_REC, rp, CM_RW)) {
    uint32_t sz = _io->size(CH_REC);
    if (sz >= REC_HDR && rd(CH_REC, 0, &_rh, sizeof(_rh)) && memcmp(_rh.magic, "TLC2", 4) == 0 &&
        _rh.recSize == REC_SIZE && _rh.slots <= CAT_MAX_TALES + 1) {
      uint32_t fit = (sz - REC_HDR) / REC_SIZE;
      if (fit < _rh.slots) _rh.slots = fit;   // torn append: drop the partial slot
      recOk = true;
    } else {
      _io->close(CH_REC);
      char bad[CAT_PATH_MAX]; catPath(bad, "rec.bad");
      _io->remove(bad); _io->rename(rp, bad);
    }
  }
  if (!recOk && !createRec(rp)) return false;

  // Recount live slots / free list sanity is cheap enough only via a scan;
  // the header is trusted unless it is impossible.
  if (_rh.live > _rh.slots || _rh.freeHead > _rh.slots) {
    // Repair: rebuild live count and the free list with one sequential scan.
    CatRec r; _rh.live = 0; _rh.freeHead = 0;
    for (uint32_t s = _rh.slots; s-- > 0;) {
      if (!recReadPrefix((int)s, r)) break;
      if (r.used == REC_USED) _rh.live++;
      else { r.nextFree = _rh.freeHead; wr(CH_REC, recOff((int)s), &r, REC_PREFIX); _rh.freeHead = s + 1; }
    }
    rhWrite();
  }
  _ready = true;   // the rebuild helpers below need it

  // idx.bin
  bool idxOk = false;
  if (_io->exists(ip) && _io->open(CH_IDX, ip, CM_RW)) {
    uint32_t sz = _io->size(CH_IDX);
    if (sz >= IDX_HDR && rd(CH_IDX, 0, &_ih, sizeof(_ih)) && memcmp(_ih.magic, "TLH1", 4) == 0 &&
        _ih.cap >= IDX_MIN_CAP && (_ih.cap & (_ih.cap - 1)) == 0 && sz >= IDX_HDR + _ih.cap * 4 &&
        _ih.used == _rh.live) idxOk = true;
  }
  if (!idxOk && !catRebuildIndex()) { _ready = false; return false; }

  // ord.bin
  bool ordOk = false;
  if (_io->exists(op) && _io->open(CH_ORD, op, CM_RW)) {
    uint32_t sz = _io->size(CH_ORD);
    if (sz >= ORD_HDR && rd(CH_ORD, 0, &_oh, sizeof(_oh)) && memcmp(_oh.magic, "TLO1", 4) == 0 &&
        !_oh.dirty && _oh.count <= _rh.live && sz >= ORD_HDR + (uint32_t)_oh.count * 2) ordOk = true;
  }
  if (!ordOk && !catRebuildOrder()) { _ready = false; return false; }
  return true;
}

void catEnd() {
  if (!_io) return;
  for (uint8_t h = 0; h < CH_COUNT; h++) _io->close(h);
  _ready = false;
}

bool catReady() { return _ready; }
void catFlush() {
  if (!_io) return;
  for (uint8_t h = 0; h < CH_COUNT; h++) if (_io->isOpen(h)) _io->flush(h);
}
int  catCount()      { return _ready ? (int)_rh.live : 0; }
int  catViewCount()  { return _ready ? (int)_oh.count : 0; }
int  catSlotCount()  { return _ready ? (int)_rh.slots : 0; }
bool catCeilingHit() { return _ceiling; }

// ── Sync session ────────────────────────────────────────────────────────────
static void pendAppend(int slot, const char *url) {
  if (!_pendOpen) return;
  uint16_t hdr[2] = {(uint16_t)slot, (uint16_t)strlen(url)};
  if (wr(CH_PEND, _pendW, hdr, 4) && wr(CH_PEND, _pendW + 4, url, hdr[1])) {
    _pendW += 4 + hdr[1];
    catSyncStats.pending++;
  }
}

void catSyncBegin() {
  memset(_seen, 0, sizeof(_seen));
  memset(&catSyncStats, 0, sizeof(catSyncStats));
  _orderDirty = false;
  _pendW = _pendR = 0;
  _pendOpen = false;
  if (!_ready) return;   // no card: the sync still runs (config, OTA), nothing is cached
  char p[CAT_PATH_MAX]; catPath(p, "pend.bin");
  _pendOpen = _io->open(CH_PEND, p, CM_TRUNC);
  _pendW = _pendR = 0;
}

UpsertResult catSyncUpsert(const SrvTrack &t) {
  catSyncStats.srvTracks++;
  if (!_ready) return UP_ERROR;
  if (!t.trackId || !t.trackId[0] || !t.fileUrl || !t.fileUrl[0] ||
      strlen(t.trackId) >= CAT_ID_LEN) {
    catSyncStats.ignored++;
    return UP_IGNORED;
  }
  const char *label = (t.label && t.label[0]) ? t.label : "(no name)";
  int s = catFind(t.trackId);
  if (s < 0) {
    TrackMeta m;
    memset(&m, 0, sizeof(m));
    cpyz(m.trackId, t.trackId, sizeof(m.trackId));
    catCopyUtf8(m.label, label, sizeof(m.label));   // 3.7.52: UTF-8 safe
    m.sentAt = t.sentAt;
    // (int64_t) keeps the ternary signed (a negative playOrder must not wrap)
    m.playOrder = t.playOrder ? t.playOrder : (int64_t)t.sentAt;
    m.durationSec = t.durationSec;
    m.pinned = m.reportedPinned = t.pinned;   // seeded from the server
    // A file can already be on the card (an earlier catalog / a rollback).
    char p[CAT_PATH_MAX]; catTrackPath(m.trackId, p, sizeof(p));
    m.hasFile = _io->exists(p);
    s = addInternal(m);
    if (s < 0) { catSyncStats.full++; return UP_FULL; }
    seenSet(s);
    if (!m.hasFile) pendAppend(s, t.fileUrl);
    if (t.pinned) _orderDirty = true;
    catSyncStats.added++;
    return UP_ADDED;
  }

  CatRec r;
  if (!recRead(s, r)) return UP_ERROR;
  CatRec old = r;
  // label + playOrder follow the server; a local pin change that is still
  // unreported (pinned != reportedPinned) wins over the server's value.
  // 3.7.52: compare with the label as it would be STORED (cut at a UTF-8
  // boundary), or a long label would differ on every sync and be rewritten.
  {
    char lab[CAT_LABEL_LEN] = {0};
    catCopyUtf8(lab, label, sizeof(lab));
    if (strcmp(r.label, lab) != 0) memcpy(r.label, lab, sizeof(lab));
  }
  // (the parser already substituted sentAt for a missing playOrder, as 3.7.19 did)
  if (r.playOrder != t.playOrder) r.playOrder = t.playOrder;
  bool pin = r.flags & F_PINNED, rpin = r.flags & F_REP_PINNED;
  if (pin == rpin && pin != t.pinned) {
    if (t.pinned) r.flags |= (F_PINNED | F_REP_PINNED);
    else          r.flags &= (uint8_t)~(F_PINNED | F_REP_PINNED);
  }
  bool changed = memcmp(&r, &old, sizeof(r)) != 0;
  if (changed) {
    recWrite(s, r);
    _mirrorDirty = true;
    SortKey ko = keyOf(old, s), kn = keyOf(r, s);
    if (keyCmp(&ko, &kn) != 0) _orderDirty = true;
  }
  if (seenGet(s)) { catSyncStats.duplicates++; return UP_DUPLICATE; }
  seenSet(s);
  if ((r.flags & F_FAILED) || !(r.flags & F_HASFILE)) pendAppend(s, t.fileUrl);
  if (changed) { catSyncStats.updated++; return UP_UPDATED; }
  catSyncStats.unchanged++;
  return UP_UNCHANGED;
}

// One sequential pass over rec.bin. The order is re-sorted only when it can
// be stale: a sort key changed during the sync, or a listed tale was pruned
// (pruning skips the per-tale ord.bin shift). In the steady state (nothing
// changed on the server) a sync costs no sort and no writes at all.
int catSyncPrune() {
  if (!_ready) return 0;
  CatRec r;
  int pruned = 0;
  bool resort = _orderDirty;
  for (uint32_t s = 0; s < _rh.slots; s++) {
    if (!recReadPrefixId((int)s, r)) break;
    if (r.used != REC_USED) continue;
    if (!seenGet((int)s) && !catIsFabricated(r.trackId)) {
      bool vis = recVisible(r);
      if (removeInternal((int)s, true, false)) { pruned++; if (vis) resort = true; }
    }
  }
  if (resort) catRebuildOrder();
  catSyncStats.pruned = (uint16_t)pruned;
  return pruned;
}

void catSyncAbort() {
  if (_ready && _orderDirty) catRebuildOrder();
}

bool catPendingOpen() {
  if (!_pendOpen) return false;
  _io->flush(CH_PEND);
  _pendR = 0;
  return true;
}

bool catPendingNext(int &slot, char *url, size_t urlCap) {
  if (!_pendOpen || _pendR + 4 > _pendW) return false;
  uint16_t hdr[2];
  if (!rd(CH_PEND, _pendR, hdr, 4)) return false;
  slot = hdr[0];
  if (hdr[1] + 1u > urlCap) {
    url[0] = '\0';   // too long for the caller's buffer: reported, skipped
  } else {
    if (!rd(CH_PEND, _pendR + 4, url, hdr[1])) return false;
    url[hdr[1]] = '\0';
  }
  _pendR += 4 + hdr[1];
  return true;
}

void catPendingClose() {
  if (_pendOpen) {
    _io->close(CH_PEND);
    char p[CAT_PATH_MAX]; catPath(p, "pend.bin");
    _io->remove(p);
  }
  _pendOpen = false;
}

void catSetFileState(int slot, bool hasFile, bool failed) {
  TrackMeta m;
  if (!catGet(slot, m)) return;
  m.hasFile = hasFile; m.failed = failed;
  catPut(slot, m);
}

// ── Rollback mirror ─────────────────────────────────────────────────────────
static bool         _mOk;
static uint32_t     _mOff;
static void mPut(const char *s, size_t n) {
  if (_mOk && n) { _mOk = wr(CH_TMP, _mOff, s, (uint32_t)n); _mOff += (uint32_t)n; }
}
static void mStr(const char *s) { mPut(s, strlen(s)); }
static void mJsonStr(const char *s, size_t maxBytes) {
  // UTF-8 safe truncation to maxBytes, JSON escaping
  size_t n = strlen(s);
  if (n > maxBytes) { n = maxBytes; while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }
  mPut("\"", 1);
  char esc[8];
  size_t run = 0;
  for (size_t i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c == '"' || c == '\\' || c < 0x20) {
      mPut(s + run, i - run);
      if (c == '"') mPut("\\\"", 2);
      else if (c == '\\') mPut("\\\\", 2);
      else { snprintf(esc, sizeof(esc), "\\u%04x", c); mPut(esc, 6); }
      run = i + 1;
    }
  }
  mPut(s + run, n - run);
  mPut("\"", 1);
}

static void mEntry(const CatRec &r, bool first) {
  char num[200];
  char id[CAT_ID_LEN]; cpyz(id, r.trackId, sizeof(id));
  char lab[CAT_LABEL_LEN]; cpyz(lab, r.label, sizeof(lab));
  mStr(first ? "{\"id\":" : ",{\"id\":");
  mJsonStr(id, CAT_ID_LEN - 1);
  mStr(",\"label\":");
  mJsonStr(lab, 63);   // 3.7.19 keeps 63 bytes
  snprintf(num, sizeof(num),
           ",\"sentAt\":%llu,\"ord\":%lld,\"dur\":%.3f,\"played\":%s,\"rep\":%s,\"pin\":%s,"
           "\"prep\":%s,\"pos\":%lu,\"failed\":%s}",
           (unsigned long long)r.sentAt, (long long)r.playOrder, (double)r.durationSec,
           (r.flags & F_PLAYED) ? "true" : "false", (r.flags & F_REP_PLAYED) ? "true" : "false",
           (r.flags & F_PINNED) ? "true" : "false", (r.flags & F_REP_PINNED) ? "true" : "false",
           (unsigned long)r.resumePosSec,
           // a tale without its file reads as failed to 3.7.19 -> it re-fetches it
           ((r.flags & F_FAILED) || !(r.flags & F_HASFILE)) ? "true" : "false");
  mStr(num);
}

bool catWriteMirror(const char *jsonPath) {
  if (!_ready) return false;
  char tmp[CAT_PATH_MAX];
  snprintf(tmp, sizeof(tmp), "%s.tmp", jsonPath);
  if (!_io->open(CH_TMP, tmp, CM_TRUNC)) return false;
  _mOk = true; _mOff = 0;
  uint32_t gen = _rh.mirrorGen + 1;
  char head[48];
  snprintf(head, sizeof(head), "{\"mirror\":%lu,\"tracks\":[", (unsigned long)gen);
  mStr(head);
  // 3.7.19 parses catalog.json into a 16 KB ArduinoJson pool: stay well under.
  const uint32_t BUDGET = 13000;
  uint32_t est = 0;
  int written = 0;
  CatRec r;
  // Visible tales in list order first ...
  for (uint32_t p = 0; p < _oh.count && written < CAT_MIRROR_MAX; p++) {
    int s = ordAt(p);
    if (s < 0 || !recRead(s, r) || r.used != REC_USED) continue;
    est += 200 + (uint32_t)strnlen(r.trackId, CAT_ID_LEN) + (uint32_t)strnlen(r.label, 63);
    if (est > BUDGET) break;
    mEntry(r, written == 0);
    written++;
  }
  // ... then hidden ones (no file yet / failed), so 3.7.19 still knows them.
  for (uint32_t s = 0; s < _rh.slots && written < CAT_MIRROR_MAX && est <= BUDGET; s++) {
    if (!recRead((int)s, r) || r.used != REC_USED || recVisible(r)) continue;
    est += 200 + (uint32_t)strnlen(r.trackId, CAT_ID_LEN) + (uint32_t)strnlen(r.label, 63);
    if (est > BUDGET) break;
    mEntry(r, written == 0);
    written++;
  }
  mStr("]}");
  bool ok = _mOk;
  _io->close(CH_TMP);
  if (!ok) { _io->remove(tmp); return false; }
  _io->remove(jsonPath);
  if (!_io->rename(tmp, jsonPath)) return false;
  _rh.mirrorGen = gen;   // only after the file is in place (see catMirrorIsCurrent)
  rhWrite();
  _io->flush(CH_REC);
  _mirrorDirty = false;
  return true;
}

bool     catMirrorDirty() { return _mirrorDirty; }
void     catMarkDirty()   { _mirrorDirty = true; }
uint32_t catMirrorGen()   { return _rh.mirrorGen; }

bool catMirrorIsCurrent(const char *jsonPath) {
  if (!_ready || !_io->open(CH_TMP, jsonPath, CM_READ)) return false;
  char head[40];
  uint32_t sz = _io->size(CH_TMP);
  uint32_t n = sz < sizeof(head) - 1 ? sz : sizeof(head) - 1;
  bool ok = rd(CH_TMP, 0, head, n);
  _io->close(CH_TMP);
  if (!ok) return false;
  head[n] = '\0';
  unsigned long gen = 0;
  if (sscanf(head, "{\"mirror\":%lu", &gen) != 1) return false;
  return gen == _rh.mirrorGen;
}

int catImportEntry(const TrackMeta &in) {
  if (!_ready || !in.trackId[0]) return -1;
  TrackMeta m = in;
  char p[CAT_PATH_MAX]; catTrackPath(m.trackId, p, sizeof(p));
  m.hasFile = _io->exists(p);
  int s = catFind(m.trackId);
  if (s >= 0) return catPut(s, m) ? s : -1;
  return addInternal(m);
}

// ── Bench ───────────────────────────────────────────────────────────────────
int catFabricate(int n) {
  if (!_ready) return 0;
  int made = 0;
  _bulk = true;
  int base = 0;
  // continue numbering after existing fabricated tales
  while (base < CAT_MAX_TALES) {
    char id[CAT_ID_LEN]; snprintf(id, sizeof(id), "~fab-%05d", base);
    if (catFind(id) < 0) break;
    base++;
  }
  for (int i = 0; i < n; i++) {
    TrackMeta m;
    memset(&m, 0, sizeof(m));
    snprintf(m.trackId, sizeof(m.trackId), "~fab-%05d", base + i);
    snprintf(m.label, sizeof(m.label), "Bench tale %d with a long marquee title", base + i);
    m.sentAt = 1790000000000ULL + (uint64_t)(base + i) * 60000ULL;
    m.playOrder = -(int64_t)m.sentAt;
    m.durationSec = 300.0f;
    m.fullyPlayed = m.reportedPlayed = (i % 3) == 0;
    m.pinned = m.reportedPinned = (i % 97) == 0;
    m.hasFile = true;
    if (catAdd(m) < 0) break;
    made++;
  }
  _bulk = false;
  catRebuildOrder();
  return made;
}

int catUnfabricate() {
  if (!_ready) return 0;
  int removed = 0;
  CatRec r;
  for (uint32_t s = 0; s < _rh.slots; s++) {
    if (!recReadPrefixId((int)s, r)) break;
    if (r.used == REC_USED && catIsFabricated(r.trackId) && removeInternal((int)s, false, false)) removed++;
  }
  if (removed) catRebuildOrder();
  return removed;
}
