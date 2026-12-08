#pragma once
#include <Arduino.h>
#include "constants.h"
#include "catalog_store.h"
#include "device_config.h"   // 3.7.25: DevCfgRead

// sd_util -- SD card (SPI SD.h on the Lolin D32), the device side of the SD
// catalog (catalog_store.h, FW 3.7.20) and tale downloads.
//
// History: up to 3.7.19 this file held the whole catalog in RAM
// (TrackMeta _tracks[MAX_TRACKS=64]) persisted as one /messages/catalog.json
// parsed into a 16 KB ArduinoJson document. The catalog MODEL is unchanged
// (two-way played/pinned dirty flags, signed playOrder -- TaleLight's own,
// deliberately not StoryBox's one-way manifest_util), but it now lives on the
// card with O(1) RAM and no fixed tale limit.
//
// File I/O for the catalog goes straight to the ESP-IDF VFS with POSIX fds
// (open/lseek/read/write on "/sd/..."), not Arduino File: an Arduino File
// gets a 4 KB stdio buffer per open handle, and the catalog keeps three
// handles open for the whole wake. FatFs' own 512 B sector buffer per file
// is the only cache.

bool setupSD();
// 3.7.61: unmount + SPI.end() before the rail goes off (rail_power.cpp, every
// rail-off); sdReady() is false afterwards. No-op if setupSD() never ran.
void sdPowerDown();
// false also once the fail-fast guard switched the card off for this wake
// (3.7.39, sd_guard.h): every SD path checks this and skips the card.
bool sdReady();
// 3.7.39: why the card is unusable (SdFault: SDF_NONE / SDF_NO_CARD /
// SDF_IO), the mount time and the guard's failure stats (boot timeline log).
uint8_t  sdFault();
uint32_t sdMountMs();
uint16_t sdGuardFailures();
uint32_t sdGuardFailMs();

// 3.7.24: /config/device.json -- the light's local copy of the owner's
// touch sensitivity (read at startup, rewritten when a sync delivers a new
// value). 3.7.25: stores the physical touchPressDropPct (device_config.h);
// a 3.7.24 level file reads back as DEVCFG_LEGACY_LEVEL. DEVCFG_NONE if the
// card/file/key is missing or unparsable.
DevCfgRead sdDeviceConfigRead();
// 3.7.34: the file also holds the touch input (deviceConfigFormatInput()).
bool sdDeviceConfigWrite(uint16_t pressDropX10, const TouchInputCfg &input, bool rot180, bool amp13);   // 0 = default (null); 3.7.40: + screenRotation; 3.7.55: + ampGainDb

// Opens the SD catalog (/messages/cat/). On the first boot of 3.7.20 it
// imports /messages/catalog.json (a copy is kept as
// /messages/cat/catalog-pre-3.7.20.json), and after a rollback to an older
// firmware it merges that firmware's catalog.json back in. Keeps the
// 3.7.19-compatible catalog.json mirror current.
void catalogLoad();
// Writes the rollback mirror if anything changed since the last one and
// flushes the catalog files. Call where 3.7.19 called catalogSave().
void catalogCommit();

CatIo *sdCatIo();

String trackFilePath(const char *trackId);
bool   trackFileExists(const char *trackId);   // SD.exists -- one directory scan; not per row

// Free space on the card in bytes (FAT free count; FatFs caches it after the
// first call per mount -- call it once per sync, only when downloading).
uint64_t sdFreeBytes();

// Download url to SD as the given tale's file. Progress callback: called once
// with (-1, 0) on start, then after EVERY chunk read (3.7.23; was once per
// integer percent) with percent = 0-100 (-1 if the server sent no
// Content-Length) and bytes = body bytes received so far. Callers dedupe
// whatever must not redraw per chunk (the OLED percent). *freeBytes (if given) is the remaining
// space budget: a download whose Content-Length (or, unknown, DL_ASSUMED_BYTES)
// plus SD_FREE_MARGIN_BYTES doesn't fit is refused before anything is
// written and *sdFull is set; on success the budget shrinks by the file size.
typedef void (*DownloadProgressCb)(int percent, uint32_t bytes);
// 3.7.23: body transfer time (ms, first body byte wait to last byte) of the
// last successful downloadTrack(), for the ev=dl remote-log record.
uint32_t downloadLastBodyMs();
uint32_t downloadLastBytes();     // body bytes of that download
// 3.7.32: abortFn (optional) is polled before the request and between two
// chunks; when it returns true the transfer stops there, the connection is
// closed, the .part file is deleted (nothing partial is kept across calls)
// and downloadLastAborted() is true. A file whose last byte had already
// arrived is still completed (renamed into place).
typedef bool (*DownloadAbortFn)();
bool downloadLastAborted();       // the last downloadTrack() returned false because of abortFn
// 3.7.53: within ONE call a stall / dropped connection resumes
// with a Range request (DL_MAX_RESUMES), and a 400/401/403 on the signed
// audio URL asks freshFn for a fresh one (signed GET /trackUrl,
// DL_MAX_URL_REFRESH) and resumes with it. freshFn writes a NUL-terminated
// URL into out and returns true, or false (none / request failed).
typedef bool (*DownloadFreshUrlFn)(const char *trackId, char *out, size_t cap, void *ctx);
struct DownloadStats { uint8_t resumes, refreshes, end; int lastHttp; };   // of the last downloadTrack()
const DownloadStats &downloadLastStats();
bool downloadTrack(const char *url, const char *trackId, DownloadProgressCb cb = nullptr,
                   uint64_t *freeBytes = nullptr, bool *sdFull = nullptr, DownloadAbortFn abortFn = nullptr,
                   DownloadFreshUrlFn freshFn = nullptr, void *freshCtx = nullptr);
