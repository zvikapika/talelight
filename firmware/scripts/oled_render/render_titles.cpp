// FW 3.7.52 render harness part: UTF-8 tale titles through the REAL firmware
// path -- title_text.cpp (titleClean / titleRowLabel, as main.cpp's
// formatRowLabel + dlOne use them) and common-oled-util drawList()
// (list + selected-row marquee), drawMenu() (track menu title) and
// drawProgress() (download screen). Writes, per sample title:
//   title_<name>_list, _menu, _marquee_<ms>, _download   (+ a 180-degree list)
// Fails (count > 0) if a sample that should be fully covered draws a box, or
// if the fallback sample draws none.
// 3.7.54 (common-oled-util v1.7.0): Hebrew samples (he_*: right-to-left,
// minimal bidi), a Hebrew list overview and its 180-degree panel buffer;
// a Hebrew sample also fails when its paragraph direction is wrong.
#include <Arduino.h>
#include <common_oled_util.h>
#include "oled_bidi.h"
#include "title_text.h"
#include "catalog_store.h"   // CAT_LABEL_LEN

extern uint32_t g_harnessNowMs;

namespace {
struct Sample { const char *name; const char *label; bool expectBoxes; bool rtl; };
const Sample kSamples[] = {
  {"cafe",     "Caf\xC3\xA9", false, false},
  {"grosse",   "Gr\xC3\xB6\xC3\x9F" "e", false, false},
  {"lodz",     "\xC5\x81\xC3\xB3" "d\xC5\xBA", false, false},
  {"greek",    "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC", false, false},
  {"russian",  "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", false, false},
  {"bedtime",  "It\xE2\x80\x99s bedtime\xE2\x80\xA6", false, false},
  // Grandma’s story – Łódź, Ελληνικά & Привет: “The Little Prince” • Ch. 3
  {"long_mixed", "Grandma\xE2\x80\x99s story \xE2\x80\x93 \xC5\x81\xC3\xB3" "d\xC5\xBA, "
                 "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC & "
                 "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82: \xE2\x80\x9CThe Little Prince\xE2\x80\x9D "
                 "\xE2\x80\xA2 Ch. 3", false, false},
  // decomposed input (e + U+0301) composes to the same "Café"
  {"cafe_nfd", "Cafe\xCC\x81", false, false},
  // ASCII stays as before
  {"ascii",    "Bedtime story 5", false, false},
  // שלום 🙂 Shalom: 3.7.54 draws the Hebrew; the emoji is still the box
  {"fallback", "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xF0\x9F\x99\x82 Shalom", true, true},
};
// 3.7.54: Hebrew
const Sample kHebrew[] = {
  // לילה טוב
  {"he_laila_tov", "\xD7\x9C\xD7\x99\xD7\x9C\xD7\x94 \xD7\x98\xD7\x95\xD7\x91", false, true},
  // סיפור על פיל
  {"he_sipur_pil", "\xD7\xA1\xD7\x99\xD7\xA4\xD7\x95\xD7\xA8 \xD7\xA2\xD7\x9C \xD7\xA4\xD7\x99\xD7\x9C", false, true},
  // שלום Noa 3
  {"he_shalom_noa", "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D Noa 3", false, true},
  // Café + עברית (LTR paragraph: starts with Latin)
  {"he_cafe_ivrit", "Caf\xC3\xA9 + \xD7\xA2\xD7\x91\xD7\xA8\xD7\x99\xD7\xAA", false, false},
  // סבתא מספרת: הפיל הקטן שהלך לאיבוד ביער (פרק 2) -- long: marquee + ellipsis
  {"he_long", "\xD7\xA1\xD7\x91\xD7\xAA\xD7\x90 \xD7\x9E\xD7\xA1\xD7\xA4\xD7\xA8\xD7\xAA: "
              "\xD7\x94\xD7\xA4\xD7\x99\xD7\x9C \xD7\x94\xD7\xA7\xD7\x98\xD7\x9F "
              "\xD7\xA9\xD7\x94\xD7\x9C\xD7\x9A \xD7\x9C\xD7\x90\xD7\x99\xD7\x91\xD7\x95\xD7\x93 "
              "\xD7\x91\xD7\x99\xD7\xA2\xD7\xA8 (\xD7\xA4\xD7\xA8\xD7\xA7 2)", false, true},
  // שָׁלוֹם עֲלֵיכֶם (niqqud: stripped -> שלום עליכם)
  {"he_niqqud", "\xD7\xA9\xD6\xB8\xD7\x81\xD7\x9C\xD7\x95\xD6\xB9\xD7\x9D "
                "\xD7\xA2\xD6\xB2\xD7\x9C\xD6\xB5\xD7\x99\xD7\x9B\xD6\xB6\xD7\x9D", false, true},
  // צ׳יפס, ד״ר סוס ובית־ספר [3] -- geresh, gershayim, maqaf, mirrored brackets
  {"he_punct", "\xD7\xA6\xD7\xB3\xD7\x99\xD7\xA4\xD7\xA1, \xD7\x93\xD7\xB4\xD7\xA8 \xD7\xA1\xD7\x95\xD7\xA1 "
               "\xD7\x95\xD7\x91\xD7\x99\xD7\xAA\xD6\xBE\xD7\xA1\xD7\xA4\xD7\xA8 [3]", false, true},
};
// 3.7.56 (common-oled-util v1.8.0): Arabic -- shaped on the device, right to
// left, tall (20 px) rows. UTF-8 literals (host-only harness).
const Sample kArabic[] = {
  {"ar_marhaba",   "مرحبا", false, true},
  {"ar_tusbih",    "تصبح على خير", false, true},
  {"ar_fil",       "قصة الفيل الصغير", false, true},
  {"ar_la",        "لا", false, true},                                    // lam-alef
  {"ar_salam_noa", "سلام Noa 3", false, true},
  {"ar_long",      "الأرنب الصغير يبحث عن بيته في الغابة (الجزء ٢)", false, true},   // marquee + ellipsis
  {"ar_mixed",     "سلام שלום Hello 5", false, true},                      // Arabic + Hebrew + Latin
  {"ar_latin_first", "Story 7: سلام", false, false},                      // starts with Latin: LTR line
  {"ar_persian",   "می" "\xE2\x80\x8C" "خواهم کتاب کوچک", false, true},                    // Persian letters + ZWNJ
  {"ar_harakat",   "مَرْحَبًا بِكُمْ", false, true},                         // harakat stripped
};
// 3.7.56: the Russian check (Cyrillic since 3.7.52) -- list, track menu, marquee.
const Sample kRussian[] = {
  {"ru_privet_mir", "Привет, мир", false, false},
};
const char *kDate = "02/12/26 19:30";
const char *kItems[] = {"Mark As Played", "Pin message", "Show QR", "Rotate screen 180", "Return"};

int renderSample(const Sample &s, bool (*dump)(const char *), const char *ctx0, const char *ctx2,
                 const char *ctx3, const uint32_t *frames, int nFrames) {
  int bad = 0;
  char n[96];
  char clean[CAT_LABEL_LEN], row[144], vis[256];
  titleClean(clean, sizeof(clean), s.label);
  titleRowLabel(row, sizeof(row), s.label, false, kDate);
  const int missR = oledUtf8MissingGlyphs(row, false), missB = oledUtf8MissingGlyphs(row, true);
  bool rtl = false;
  oledBidiVisual(vis, sizeof(vis), row, &rtl);
  printf("  title %-13s %3u B %3u chars  row %3d px (bold %3d)  boxes %d/%d  %s  visual: %s\n", s.name,
         (unsigned)strlen(clean), (unsigned)oledUtf8Length(clean), oledUtf8WidthPx(row, false),
         oledUtf8WidthPx(row, true), missR, missB, rtl ? "RTL" : "LTR", vis);
  if (!s.expectBoxes && (missR || missB)) { fprintf(stderr, "%s: %d/%d boxes\n", s.name, missR, missB); bad++; }
  if (s.expectBoxes && !missR) { fprintf(stderr, "%s: expected boxes\n", s.name); bad++; }
  if (rtl != s.rtl) { fprintf(stderr, "%s: direction %s\n", s.name, rtl ? "RTL" : "LTR"); bad++; }

  OledListRow rows[4] = {{ctx0, nullptr, false}, {row, nullptr, true}, {ctx2, nullptr, false}, {ctx3, nullptr, true}};
  // list: the selection changes -> marquee re-armed at t = 0 (row 1 shows its start)
  g_harnessNowMs = 0;
  drawList(rows, 4, 0, 0.42f);   // arm on another row first, so selecting row 1 is a change
  drawList(rows, 4, 1, 0.42f);
  snprintf(n, sizeof(n), "title_%s_list", s.name); dump(n);
  // marquee: 1 s linger, then 2 px / 40 ms (OledConfig defaults = main.cpp's)
  for (int i = 0; i < nFrames; i++) {
    g_harnessNowMs = frames[i];
    oledTick(0.42f);
    snprintf(n, sizeof(n), "title_%s_marquee_%04u", s.name, (unsigned)frames[i]); dump(n);
  }
  // track menu: main.cpp passes the selected row's label
  drawMenu(row, kItems, 5, 0);
  snprintf(n, sizeof(n), "title_%s_menu", s.name); dump(n);
  drawProgress("Downloading", clean, 42);
  snprintf(n, sizeof(n), "title_%s_download", s.name); dump(n);
  return bad;
}
}  // namespace

int renderTitles(bool (*dump)(const char *)) {
  int bad = 0;
  // context rows around the sample (row 1, selected, bold = unplayed)
  char ctx0[144], ctx2[144], ctx3[144];
  titleRowLabel(ctx0, sizeof(ctx0), "Goodnight moon", false, "01/12/26 20:05");
  titleRowLabel(ctx2, sizeof(ctx2), "Bedtime story 5", false, "30/11/26 19:45");
  titleRowLabel(ctx3, sizeof(ctx3), "Song for Noa", true, "28/11/26 18:10");
  const uint32_t frames[] = {1400, 2600, 4200};
  for (const Sample &s : kSamples) bad += renderSample(s, dump, ctx0, ctx2, ctx3, frames, 3);
  // all samples in one list (two screens), first row selected
  {
    static char rowsBuf[10][144];
    OledListRow rows[10];
    int cnt = 0;
    for (const Sample &s : kSamples) {
      titleRowLabel(rowsBuf[cnt], sizeof(rowsBuf[cnt]), s.label, false, kDate);
      rows[cnt] = {rowsBuf[cnt], nullptr, (cnt % 2) == 0};
      cnt++;
    }
    g_harnessNowMs = 0;
    drawList(rows, cnt, 1, -1); drawList(rows, cnt, 0, -1);
    dump("titles_all_list_a");
    drawList(rows, cnt, 4, -1);
    dump("titles_all_list_b");
    drawList(rows, cnt, 6, -1);
    dump("titles_all_list_c");
    oledSetRotate180(true);
    drawList(rows, cnt, 5, -1); drawList(rows, cnt, 6, -1);
    dump("titles_all_list_c_rot180_panel");
    oledSetRotate180(false);
  }

  // 3.7.54: Hebrew -- context rows in Hebrew too (one pinned: "* " on the right)
  char hctx0[144], hctx2[144], hctx3[144];
  titleRowLabel(hctx0, sizeof(hctx0), "\xD7\x9C\xD7\x99\xD7\x9C\xD7\x94 \xD7\x98\xD7\x95\xD7\x91", false, "01/12/26 20:05");   // לילה טוב
  titleRowLabel(hctx2, sizeof(hctx2), "Goodnight moon", false, "30/11/26 19:45");
  titleRowLabel(hctx3, sizeof(hctx3), "\xD7\xA9\xD7\x99\xD7\xA8 \xD7\x9C\xD7\xA0\xD7\x95\xD7\xA2\xD7\x94", true, "28/11/26 18:10");   // שיר לנועה
  const uint32_t hframes[] = {1400, 2600, 4200, 6000, 8000};
  for (const Sample &s : kHebrew) bad += renderSample(s, dump, hctx0, hctx2, hctx3, hframes, 5);
  {
    static char rowsBuf[8][144];
    OledListRow rows[8];
    int cnt = 0;
    for (const Sample &s : kHebrew) {
      titleRowLabel(rowsBuf[cnt], sizeof(rowsBuf[cnt]), s.label, cnt == 1, kDate);
      rows[cnt] = {rowsBuf[cnt], nullptr, (cnt % 2) == 0};
      cnt++;
    }
    g_harnessNowMs = 0;
    drawList(rows, cnt, 1, -1); drawList(rows, cnt, 0, -1);
    dump("titles_he_list_a");
    drawList(rows, cnt, 4, -1);
    dump("titles_he_list_b");
    drawList(rows, cnt, 6, -1);
    dump("titles_he_list_c");
    oledSetRotate180(true);
    drawList(rows, cnt, 1, -1); drawList(rows, cnt, 0, -1);
    dump("titles_he_list_a_rot180_panel");
    char clean[CAT_LABEL_LEN];
    titleClean(clean, sizeof(clean), kHebrew[4].label);
    drawProgress("Downloading", clean, 42);
    dump("title_he_long_download_rot180_panel");
    oledSetRotate180(false);
  }

  // 3.7.56: Arabic -- context rows Arabic + Latin (one pinned Arabic row)
  char actx0[144], actx2[144], actx3[144];
  titleRowLabel(actx0, sizeof(actx0), "ليلة سعيدة", false, "01/12/26 20:05");
  titleRowLabel(actx2, sizeof(actx2), "Goodnight moon", false, "30/11/26 19:45");
  titleRowLabel(actx3, sizeof(actx3), "أغنية لنور", true, "28/11/26 18:10");
  for (const Sample &s : kArabic) bad += renderSample(s, dump, actx0, actx2, actx3, hframes, 5);
  {
    static char rowsBuf[10][144];
    OledListRow rows[10];
    int cnt = 0;
    for (const Sample &s : kArabic) {
      titleRowLabel(rowsBuf[cnt], sizeof(rowsBuf[cnt]), s.label, cnt == 1, kDate);
      rows[cnt] = {rowsBuf[cnt], nullptr, (cnt % 2) == 0};
      cnt++;
    }
    // the firmware passes a 4-row window (BROWSE_ROWS); the tall list shows 3 of it
    g_harnessNowMs = 0;
    drawList(rows, 4, 1, 0.42f); drawList(rows, 4, 0, 0.42f);
    dump("titles_ar_list_a");
    drawList(rows + 2, 4, 3, 0.42f);
    dump("titles_ar_list_b");
    drawList(rows + 5, 4, 0, -1);
    dump("titles_ar_list_c");
    oledSetRotate180(true);
    drawList(rows, 4, 1, 0.42f); drawList(rows, 4, 0, 0.42f);
    dump("titles_ar_list_a_rot180_panel");
    char clean[CAT_LABEL_LEN];
    titleClean(clean, sizeof(clean), kArabic[5].label);
    drawProgress("Downloading", clean, 42);
    dump("title_ar_long_download_rot180_panel");
    drawMenu(rowsBuf[2], kItems, 5, 0);
    dump("title_ar_fil_menu_rot180_panel");
    oledSetRotate180(false);
    // a mixed window: Latin rows + one Arabic row -> the whole list is tall
    OledListRow mixed[4] = {{ctx0, nullptr, false}, {rowsBuf[0], nullptr, true}, {ctx2, nullptr, false}, {ctx3, nullptr, true}};
    drawList(mixed, 4, 2, 0.42f); drawList(mixed, 4, 0, 0.42f);
    dump("titles_ar_mixed_window");
  }

  // 3.7.56: Russian check (Latin context rows, the normal 4-row list)
  for (const Sample &s : kRussian) bad += renderSample(s, dump, ctx0, ctx2, ctx3, hframes, 5);
  return bad;
}
