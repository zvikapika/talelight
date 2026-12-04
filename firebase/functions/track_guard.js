'use strict';
// Track-node write guard (t_7f80094b).
//
// A track node is only meaningful with its metadata: upload writes
// {label, fileUrl, senderName, durationSeconds, sentAt, ...} in one set().
// Every later writer patches a FEW child fields (wasPlayed, pinned, deleted,
// ...). A multi-path update()/ref.update() on tracks/<id> for a node that is
// gone does not fail -- it silently CREATES a node holding only those fields.
// That is how the 'ghost' tales on TESTunitA000000000000000 were born: the
// admin "Delete device" (2026-11-01) erased the device subtree + audio, the
// light still had two played tales on SD and reported them via syncPlayed
// (-> {wasPlayed, wasPlayedAt} stubs), and the owner then deleted the two
// blank rows (-> {deleted, deletedAt} added).
//
// Rule: no writer may create or extend a track node that has no content.
// guardedTrackUpdate() applies the patch inside an RTDB transaction that
// aborts unless the CURRENT server value has content, so even a node erased
// between a check and the write is never re-created.

// Content = an audio file URL. Every real upload has one; a stub never does.
function hasTrackContent(v) {
  return !!v && typeof v === 'object' && typeof v.fileUrl === 'string' && v.fileUrl.length > 0;
}

// Keys that are safe as RTDB child names.
function validTrackId(id) {
  return typeof id === 'string' && id.length > 0 && id.length <= 128 && !/[.#$/\[\]]/.test(id);
}

// patch: plain object; a null value deletes that field.
// Resolves 'ok' (written), 'missing' (no node) or 'ghost' (node w/o content).
async function guardedTrackUpdate(ref, patch) {
  let seen = 'missing';
  const result = await ref.transaction((cur) => {
    // The Admin SDK calls this first with its (empty) local cache: returning
    // null for a null cur is a no-op write that the server rejects if the
    // node really exists, which re-runs us with the real value.
    if (cur === null || cur === undefined) { seen = 'missing'; return null; }
    if (!hasTrackContent(cur)) { seen = 'ghost'; return undefined; }  // abort
    seen = 'ok';
    const next = { ...cur };
    for (const [k, v] of Object.entries(patch)) {
      if (v === null || v === undefined) delete next[k]; else next[k] = v;
    }
    return next;
  }, undefined, false);
  if (seen === 'ok' && result.committed && hasTrackContent(result.snapshot.val())) return 'ok';
  return seen === 'ok' ? 'missing' : seen;
}

// HTTP status for a non-'ok' guard result.
function guardStatus(r) {
  return r === 'ghost' ? [409, 'Track has no metadata (ghost) -- purge it'] : [404, 'Track not found'];
}

module.exports = { hasTrackContent, validTrackId, guardedTrackUpdate, guardStatus };
