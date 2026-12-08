// 1.4.0: battery protection gates (DW01A U5 + FS8205A Q5, v4.4+): the v4.4
// review's G1-G3, still unbenched when v4.5 was ordered (v4.5 review S5).
// Most of this can only be judged on the CELL, with USB unplugged -- and
// then the console is dead (the D32's CH340 hangs off USB). So the firmware
// keeps a small log in NVS (namespace "hwprot") that survives the power
// loss a DW01A trip causes, and `prot` evaluates it once USB is back:
//   prot g1          arm the cell-insertion boot counter (G1 power-up latch)
//   prot g2 [min]    worst-load stress on the cell: 100 % volume 60 Hz, LEDs
//                    at the product maximum, Wi-Fi scanning (G2), default 10 min
//   prot g2rail [n]  n hard rail switch-ons on the cell (G2), default 200
//   prot cut         VBAT / reset logger for the over-discharge cut-off and
//                    recovery with a bench supply on J2
//   prot off|clear   disarm / forget everything
//   prot             the guided test: thresholds, the logged results, the G3
//                    and cut-off questions, one verdict
#include "hwtest.h"
#include <Preferences.h>
#include <WiFi.h>
#include <driver/gpio.h>
#include <initializer_list>

using namespace hwt;

static const char *kNs = "hwprot";
enum ProtMode : uint8_t { PM_OFF = 0, PM_G1 = 1, PM_G2 = 2, PM_CUT = 3 };
static const uint32_t kLedMaxWhite = 0x969696;   // TaleLight MAX_BRIGHTNESS 150 per channel
static const uint32_t kG2DefaultS = 600, kG2RailDefault = 200;

static uint8_t pGetU8(const char *k, uint8_t d = 0) {
  Preferences p;
  if (!p.begin(kNs, true)) return d;
  const uint8_t v = p.getUChar(k, d);
  p.end();
  return v;
}
static uint32_t pGetU32(const char *k, uint32_t d = 0) {
  Preferences p;
  if (!p.begin(kNs, true)) return d;
  const uint32_t v = p.getULong(k, d);
  p.end();
  return v;
}
static void pPutU8(const char *k, uint8_t v) {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.putUChar(k, v);
  p.end();
}
static void pPutU32(const char *k, uint32_t v) {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.putULong(k, v);
  p.end();
}
static G2Rec g2Load(int slot) {
  G2Rec r;
  memset(&r, 0, sizeof r);
  char k[8];
  snprintf(k, sizeof k, "g2_%d", slot);
  Preferences p;
  if (p.begin(kNs, true)) {
    if (p.getBytesLength(k) == sizeof r) p.getBytes(k, &r, sizeof r);
    p.end();
  }
  return r;
}
static void g2Save(int slot, const G2Rec &r) {
  char k[8];
  snprintf(k, sizeof k, "g2_%d", slot);
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.putBytes(k, &r, sizeof r);
  p.end();
}

// 1 = USB in, 0 = no USB, -1 = this revision can't tell (before v4.5).
static int usbNow() {
  if (!revHasUsbSense(gSet.board)) return -1;
  pinMode(PIN_USB_SENSE, INPUT);
  gpio_pullup_dis((gpio_num_t)PIN_USB_SENSE);
  gpio_pulldown_dis((gpio_num_t)PIN_USB_SENSE);
  delay(50);
  return digitalRead(PIN_USB_SENSE) ? 1 : 0;
}

// "I booted / I finished" on the cell, where nobody can read the console.
static void blinkGreen(int times) {
  for (int i = 0; i < times; i++) {
    railOn(false);
    ledsShowFirst(0x002000);
    delay(400);
    ledsOff();
    railOff();
    delay(300);
  }
}

// ── boot + loop hooks ───────────────────────────────────────────────────────
void protBoot() {
  const uint8_t mode = pGetU8("mode");
  if (mode == PM_OFF) return;
  const esp_reset_reason_t rr = esp_reset_reason();
  if (mode == PM_G1) {
    if (rr != ESP_RST_POWERON) {
      con("[prot] G1 armed (reset reason %d: not a power-on, not counted)\n", (int)rr);
      return;
    }
    const int usb = usbNow();
    if (usb == 1) {
      pPutU32("g1u", pGetU32("g1u") + 1);
    } else {
      pPutU32("g1n", pGetU32("g1n") + 1);
      blinkGreen(2);
    }
    con("[prot] G1 armed: %lu power-on boots without USB%s, %lu with USB. Run `prot` when done.\n",
        (unsigned long)pGetU32("g1n"), usb < 0 ? " (board can't sense USB: all counted)" : "",
        (unsigned long)pGetU32("g1u"));
  } else if (mode == PM_G2) {
    const int slot = pGetU8("g2cur");
    G2Rec r = g2Load(slot);
    if (r.state == G2_RUNNING) r.state = G2_LOST;   // the run never came back to write its end
    g2Save(slot, r);
    pPutU8("mode", PM_OFF);
    const Verdict v = evalG2(r);
    con("[prot] G2 %s run ended by a power loss / reset (reason %d): %s %s\n", g2SlotName(slot), (int)rr,
        statusName(v.status), v.text);
    if (rr == ESP_RST_BROWNOUT)
      con("[prot] reason 9 = the ESP32's own brownout detector (3V3 sagged), not a DW01A cut: check the cell/load.\n");
    else if (rr == ESP_RST_POWERON && !revHasUsbSense(gSet.board))
      con("[prot] (this board can't sense USB: a monitor reset after plugging USB back also ends here)\n");
  } else if (mode == PM_CUT) {
    pPutU32("cbt", pGetU32("cbt") + 1);
    if (rr == ESP_RST_BROWNOUT) pPutU32("cbo", pGetU32("cbo") + 1);
    if (rr == ESP_RST_POWERON) pPutU32("crv", readVbatMv());
    con("[prot] cut logger armed: %lu boots, %lu brownout resets; VBAT last %lu, lowest %lu, at the last power-on %lu mV\n",
        (unsigned long)pGetU32("cbt"), (unsigned long)pGetU32("cbo"), (unsigned long)pGetU32("cl"),
        (unsigned long)pGetU32("clo"), (unsigned long)pGetU32("crv"));
  }
}

void protPoll() {
  static uint32_t last = 0;
  static int8_t armed = -1;   // read NVS once per boot, then follow our own writes
  if (armed < 0) armed = pGetU8("mode") == PM_CUT ? 1 : 0;
  if (!armed || railIsOn() || millis() - last < 2000) return;
  last = millis();
  if (pGetU8("mode") != PM_CUT) { armed = 0; return; }
  const uint32_t mv = readVbatMv();
  const uint32_t cl = pGetU32("cl"), clo = pGetU32("clo", 0xFFFFFFFF);
  if (mv + 10 < cl || mv > cl + 10) pPutU32("cl", mv);
  if (mv < clo) pPutU32("clo", mv);
}

// ── G2 runs ─────────────────────────────────────────────────────────────────
static bool waitUsbUnplugged() {
  const int u = usbNow();
  if (u < 0) {
    con("  Unplug USB within 15 s (this board can't sense it). The console stops here.\n");
    Serial.flush();
    delay(15000);
    return true;
  }
  con("  Unplug USB now (60 s). The console stops here; LED 1 blinks green 3x when the run completes.\n");
  Serial.flush();
  const uint32_t t0 = millis();
  uint32_t lowSince = 0;
  while (millis() - t0 < 60000) {
    const bool hi = digitalRead(PIN_USB_SENSE);
    if (!hi && !lowSince) lowSince = millis();
    if (hi) lowSince = 0;
    if (lowSince && millis() - lowSince > 1500) return true;   // VBUS bleeds down in ~0.3-0.8 s
    delay(20);
  }
  con("  USB never unplugged: G2 not started\n");
  return false;
}

static void g2Run(uint8_t kind, uint32_t target) {
  if (!revHasProtection(gSet.board)) con("  NOTE board %s has no DW01A (v4.4+): this only stresses the board.\n", boardName(gSet.board));
  if (railIsOn()) railOff();
  uint32_t lo;
  const uint32_t vb = vbatPeakMv(&lo);
  if (cellMissing(vb)) {
    con("  No cell (VBAT %lu mV): G2 runs on the cell only.\n", (unsigned long)vb);
    return;
  }
  const int slot = g2Slot(kind, vb);
  if (kind == G2K_LOAD)
    con("  G2 stress %lu s at VBAT %lu mV (slot '%s'): rail on, 60 Hz at 100 %% volume (%.3f FS), every LED white at\n"
        "  150/255 (the product maximum), Wi-Fi scanning. PASS = it runs to the end with no DW01A trip (no power loss).\n"
        "  Run it at 4.2, 3.6 and 3.3 V (charge or discharge the cell between runs), with the speakers and the strip on.\n",
        (unsigned long)target, (unsigned long)vb, g2SlotName(slot), toneAmp(100));
  else
    con("  G2 %lu hard rail switch-ons (no ramp: TalkieClockie's old switch-on, ~15 A for 0.1 ms into C4), 300 ms on /\n"
        "  300 ms off, at VBAT %lu mV (4.2 V wanted). PASS = all of them with no DW01A trip.\n",
        (unsigned long)target, (unsigned long)vb);
  if (askYN("Start (then unplug USB; plug it back only after LED 1 blinks green 3x)?") != ANS_YES) return;
  if (!waitUsbUnplugged()) return;
  G2Rec r = {kind, G2_RUNNING, 0, target, 0, vb, vb};
  g2Save(slot, r);
  pPutU8("g2cur", (uint8_t)slot);
  pPutU8("mode", PM_G2);
  const bool sense = revHasUsbSense(gSet.board);
  int usbHi = 0;
  auto usbBack = [&]() {
    if (!sense) return false;
    usbHi = digitalRead(PIN_USB_SENSE) ? usbHi + 1 : 0;
    return usbHi >= 5;
  };
  if (kind == G2K_LOAD) {
    railOn(true);
    audioSilenceMs(200);
    ledsFill(kLedMaxWhite);
    audioSetTone(60, 3, toneAmp(100));
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.scanNetworks(true);
    const uint32_t t0 = millis();
    uint32_t nextS = 1, lastUsb = 0;
    while (r.done < target) {
      audioToneChunk();
      if (millis() - lastUsb >= 50) {
        lastUsb = millis();
        if (usbBack()) { r.state = G2_USB; break; }
      }
      if (millis() - t0 >= nextS * 1000) {
        r.done = nextS++;
        const uint32_t mv = readVbatMv();
        if (mv && mv < r.vMinMv) r.vMinMv = mv;
        if (WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
          WiFi.scanDelete();
          WiFi.scanNetworks(true);
        }
        ledsFill(kLedMaxWhite);   // re-sent each second: a glitched frame can't lower the load
        if (r.done % 5 == 0) g2Save(slot, r);
      }
    }
    audioSetTone(0, 3, 0);
    WiFi.scanDelete();
    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_OFF);
    ledsOff();
    railOff();
  } else {
    const uint32_t keepRamp = gRailCfg.rampMs;
    gRailCfg.rampMs = 0;   // hard switch
    for (uint32_t i = 0; i < target; i++) {
      railOnRaw();
      delay(200);
      const uint32_t mv = readVbatMv();
      if (mv && mv < r.vMinMv) r.vMinMv = mv;
      delay(100);
      railCutRaw();
      r.done = i + 1;
      if (r.done % 10 == 0) g2Save(slot, r);
      bool back = false;
      for (int k = 0; k < 15; k++) {
        delay(20);
        if (usbBack()) { back = true; break; }
      }
      if (back) { r.state = G2_USB; break; }
    }
    gRailCfg.rampMs = keepRamp;
    railOff();
  }
  if (r.state == G2_RUNNING) r.state = G2_DONE;
  g2Save(slot, r);
  pPutU8("mode", PM_OFF);
  if (r.state == G2_DONE) blinkGreen(3);
  const Verdict v = evalG2(r);
  con("  G2 %s: %s  %s\n", g2SlotName(slot), statusName(v.status), v.text);
}

// ── `prot <sub>` ────────────────────────────────────────────────────────────
static void protClear() {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.clear();
  p.end();
}

bool protCommand(const char *sub, const char *arg) {
  long v = 0;
  if (!strcasecmp(sub, "g1")) {
    pPutU32("g1n", 0);
    pPutU32("g1u", 0);
    pPutU8("mode", PM_G1);
    con("  G1 armed (DW01A power-up latch, v4.4 review G1/B2). With the board attached and NO USB:\n"
        "  1. Unplug USB. 2. Take the cell out, wait 5 s, put it back: the board boots and LED 1 blinks green twice.\n"
        "  3. Repeat 10 times; count the insertions. A board that stays dark = latched off: plug USB once to kick it\n"
        "     (that insertion failed), unplug, go on. 4. Plug USB, open the console, type `prot`.\n");
    if (!revHasUsbSense(gSet.board))
      con("  Board %s can't sense USB: the count also holds the boot(s) of plugging USB back.\n", boardName(gSet.board));
    return true;
  }
  if (!strcasecmp(sub, "g2") || !strcasecmp(sub, "g2rail")) {
    const bool rail = !strcasecmp(sub, "g2rail");
    uint32_t target = rail ? kG2RailDefault : kG2DefaultS;
    if (arg && *arg) {
      if (!parseInt(arg, &v) || v < 1 || v > (rail ? 2000 : 120)) {
        con(rail ? "  usage: prot g2rail [1-2000 switch-ons]\n" : "  usage: prot g2 [1-120 minutes]\n");
        return true;
      }
      target = rail ? (uint32_t)v : (uint32_t)v * 60;
    }
    g2Run(rail ? G2K_RAIL : G2K_LOAD, target);
    return true;
  }
  if (!strcasecmp(sub, "cut")) {
    for (const char *k : {"cl", "clo", "cbo", "cbt", "crv"}) pPutU32(k, 0);
    pPutU32("clo", 0xFFFFFFFF);
    pPutU8("mode", PM_CUT);
    con("  Cut logger armed: VBAT every 2 s (rail off) and each boot's reset reason go to NVS.\n"
        "  Over-discharge cut-off / recovery, bench supply instead of the cell (current limit 0.5 A), NO USB:\n"
        "  1. J2 at 3.7 V, board running. Meter on TP2 (BAT_N) -> TP6 (GND): ~0 mV.\n"
        "  2. Lower the supply 0.05 V per 5 s. The DW01A cuts at %lu-%lu mV: TP2-TP6 jumps to ~the supply voltage and\n"
        "     the board goes dark (the D32's 3V3 may brown out a little before; the logger shows it).\n"
        "  3. Raise it again in steps. Write down where the board comes back (release %lu-%lu mV, or only with USB).\n"
        "  4. At 3.7 V plug USB, type `prot`.\n",
        (unsigned long)kOdCutMinMv, (unsigned long)kOdCutMaxMv, (unsigned long)kOdRelMinMv, (unsigned long)kOdRelMaxMv);
    return true;
  }
  if (!strcasecmp(sub, "off")) {
    pPutU8("mode", PM_OFF);
    con("  protection logger off (results kept; `prot clear` forgets them)\n");
    return true;
  }
  if (!strcasecmp(sub, "clear")) {
    protClear();
    con("  protection results cleared\n");
    return true;
  }
  return false;
}

// ── the `prot` test ─────────────────────────────────────────────────────────
void tProt() {
  const uint8_t b = gSet.board;
  if (!revHasProtection(b)) {
    report(ST_SKIP, "board %s: no DW01A/FS8205A (v4.4+)", boardName(b));
    return;
  }
  railOff();
  uint32_t lo;
  const uint32_t vb = vbatPeakMv(&lo);
  const int usb = usbNow();
  con("  Cell protection U5 DW01A + Q5 FS8205A (low side, after Q4). VBAT %lu-%lu mV%s, USB %s\n", (unsigned long)lo,
      (unsigned long)vb, cellMissing(vb) ? " = NO CELL" : "", usb < 0 ? "not sensed" : usb ? "in" : "out");
  con("  DW01A: over-discharge cut %lu-%lu mV (release %lu-%lu), overcharge 4250-4350 (TP4054 stops at 4200),\n"
      "  over-current %lu-%lu mV across Q5 (7 ms), short 0.82-1.75 V (0.4 ms). A cut = the board loses power, no log.\n",
      (unsigned long)kOdCutMinMv, (unsigned long)kOdCutMaxMv, (unsigned long)kOdRelMinMv, (unsigned long)kOdRelMaxMv,
      (unsigned long)kOcMinMv, (unsigned long)kOcMaxMv);
  con("  Fallback for dev boards if G1/G2 fail: a wire TP2 (BAT_N) -> TP6 (GND) bypasses the protection (= v4.3).\n");
  const uint8_t mode = pGetU8("mode");
  if (mode != PM_OFF) con("  logger armed: %s\n", mode == PM_G1 ? "G1" : mode == PM_G2 ? "G2 (run in flight?)" : "cut");

  // G1
  Status sAll = ST_NONE;
  auto acc = [&](Status s) { if (s != ST_SKIP && s != ST_NONE) sAll = sAll == ST_NONE ? s : worse(sAll, s); };
  const uint32_t g1n = pGetU32("g1n"), g1u = pGetU32("g1u");
  Verdict g1 = evalG1(0, 0, true);
  con("\n  G1 power-up latch: %lu boots without USB, %lu with USB logged. PASS: a boot on every one of >= %d insertions.\n",
      (unsigned long)g1n, (unsigned long)g1u, kG1MinTries);
  if (g1n + g1u == 0) {
    con("     not run: type `prot g1`, then follow the steps.\n");
  } else if (!gAbort) {
    long ins = 0;
    if (askNumber("G1: how many times did you insert the cell?", &ins)) g1 = evalG1(ins, g1n, usb >= 0);
    if (mode == PM_G1) pPutU8("mode", PM_OFF);
  }
  con("     G1 %s  %s\n", statusName(g1.status), g1.text);
  acc(g1.status);

  // G2
  con("\n  G2 over-current nuisance trip. B1 first: Q5 drop TP2 -> TP6 at a known ~1 A: 40-55 mOhm = per-FET Rds (trip\n"
      "  2.2-4.4 A), 20-27 mOhm = S-S (4.3-8.7 A). PASS: no trip in all four runs below (`prot g2` x3 voltages, `prot g2rail`).\n");
  Status g2s = ST_NONE;
  int g2run = 0, g2pass = 0;
  for (int s = 0; s < kG2Slots; s++) {
    const G2Rec r = g2Load(s);
    const Verdict v = evalG2(r);
    con("     %-10s %-4s %s\n", g2SlotName(s), statusName(v.status), v.text);
    if (v.status == ST_SKIP) continue;
    g2run++;
    g2pass += v.status == ST_PASS;
    g2s = g2s == ST_NONE ? v.status : worse(g2s, v.status);
  }
  if (g2run && g2s == ST_PASS && g2run < kG2Slots) g2s = ST_WARN;   // incomplete
  acc(g2s);

  // G3
  con("\n  G3 reversed cell (v4.4 B6): bench supply 4.0 V, 100 mA limit, REVERSED on J2.\n"
      "     No USB: only uA flow. With USB: current <= the charger trickle; after 10 min Q4/Q5/U5 are cool (note U5\n"
      "     VCC-GND); then normal polarity: the board boots and `battery` reads right.\n");
  Status g3 = ST_SKIP;
  if (!gAbort) {
    const Answer a = askYN("G3 done and all of that held?");
    g3 = a == ANS_YES ? ST_PASS : a == ANS_NO ? ST_FAIL : ST_SKIP;
  }
  acc(g3);

  // Over-discharge cut-off / recovery
  const uint32_t cbt = pGetU32("cbt");
  con("\n  Cut-off / recovery (`prot cut` first): logged %lu boots, %lu brownout resets, VBAT last %lu, lowest %lu,\n"
      "  at the last power-on %lu mV. PASS: TP2-TP6 jumps (board dark) at %lu-%lu mV, and it comes back on raising\n"
      "  the supply (release %lu-%lu mV) or at the latest with USB.\n",
      (unsigned long)cbt, (unsigned long)pGetU32("cbo"), (unsigned long)pGetU32("cl"),
      (unsigned long)(pGetU32("clo", 0xFFFFFFFF) == 0xFFFFFFFF ? 0 : pGetU32("clo")), (unsigned long)pGetU32("crv"),
      (unsigned long)kOdCutMinMv, (unsigned long)kOdCutMaxMv, (unsigned long)kOdRelMinMv, (unsigned long)kOdRelMaxMv);
  Status cut = ST_SKIP;
  if (!gAbort) {
    const Answer a = askYN("Cut-off and recovery as above?");
    cut = a == ANS_YES ? ST_PASS : a == ANS_NO ? ST_FAIL : ST_SKIP;
  }
  if (mode == PM_CUT && cut != ST_SKIP) pPutU8("mode", PM_OFF);
  acc(cut);

  if (sAll == ST_NONE) sAll = ST_SKIP;
  report(sAll, "G1 %s, G2 %d/%d ok, G3 %s, cut %s", statusName(g1.status), g2pass, kG2Slots, statusName(g3),
         statusName(cut));
}
