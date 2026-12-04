'use strict';

// TaleLight has exactly ONE hardware variant: the PCBV3 board (decision
// 2026-11-29, t_52b400f7). Every TaleLight-nextgen firmware since 3.0.0 sends
// hwId=PCBV3 on checkUpdate (firmware/include/constants.h HW_ID), and the
// firmware store keeps its per-hwId shape (tale-light/firmware/PCBV3/<key>,
// tale-light/config/activeFirmware/PCBV3, Storage firmware/PCBV3/<key>.bin)
// so the fleet's OTA path is unchanged. Anything else (the retired gen-1
// ESP32S3_AUDIOBOARD, PCBV1/PCBV2 of sibling products) is refused.
const HW_ID = 'PCBV3';

// -> { ok: true, hwId: 'PCBV3' } or { ok: false, status: 400, error }.
// A missing/empty hwId means PCBV3 (no shipped firmware omits it, but an
// absent value can only come from this product's own board).
function resolveHwId(value) {
  if (value === undefined || value === null || value === '') return { ok: true, hwId: HW_ID };
  if (value === HW_ID) return { ok: true, hwId: HW_ID };
  const shown = String(value).slice(0, 40);
  return { ok: false, status: 400, error: `Unsupported hwId "${shown}": TaleLight supports only ${HW_ID}` };
}

module.exports = { HW_ID, resolveHwId };
