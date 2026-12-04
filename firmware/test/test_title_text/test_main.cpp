// FW 3.7.52: title_text -- the on-screen form of tale titles (UTF-8 end to end).
// 3.7.56: + Arabic (clean / row label; the shaped row fits the renderer).
#include <unity.h>
#include <string.h>
#include "title_text.h"
#include "oled_text.h"
#include "oled_arabic.h"   // 3.7.56 (common-oled-util v1.8.0)
#include "oled_bidi.h"
#include "catalog_store.h"   // CAT_LABEL_LEN

void setUp() {}
void tearDown() {}

// 3.7.54: the date is a left-to-right isolate (LRI ... PDI)
#define LRI "\xE2\x81\xA6"
#define PDI "\xE2\x81\xA9"
#define TAIL " - " LRI "02/12/26 07:30" PDI

static bool validUtf8(const char *s) {
  const char *p = s;
  uint32_t cp;
  while ((cp = oledUtf8Next(&p)) != 0) if (cp == OLED_CP_REPLACEMENT) return false;
  return true;
}

static void test_ascii_titles_unchanged() {
  char out[136];
  titleRowLabel(out, sizeof(out), "Bedtime story 5", false, "02/12/26 07:30");
  TEST_ASSERT_EQUAL_STRING("Bedtime story 5 - " LRI "02/12/26 07:30" PDI, out);
  titleRowLabel(out, sizeof(out), "Grandma's tale", true, "01/01/26 00:00");
  TEST_ASSERT_EQUAL_STRING("* Grandma's tale - " LRI "01/01/26 00:00" PDI, out);
}

static void test_hebrew_titles() {
  char out[144];
  // שלום Noa 3, pinned: the title stays in logical order (the bidi happens in
  // the renderer), the date is isolated
  titleRowLabel(out, sizeof(out), "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D Noa 3", true, "02/12/26 07:30");
  TEST_ASSERT_EQUAL_STRING("* \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D Noa 3" TAIL, out);
  // niqqud is stripped: שָׁלוֹם -> שלום; a dagesh presentation form -> the letter
  char t[CAT_LABEL_LEN];
  titleClean(t, sizeof(t), "\xD7\xA9\xD6\xB8\xD7\x81\xD7\x9C\xD7\x95\xD6\xB9\xD7\x9D \xEF\xAC\xB1");
  TEST_ASSERT_EQUAL_STRING("\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\x91", t);
  // a title of only niqqud reads as untitled
  titleClean(t, sizeof(t), "\xD6\xB8\xD6\xB9");
  TEST_ASSERT_EQUAL_STRING("(untitled)", t);
}

static void test_utf8_titles_kept() {
  // the task's sample titles go through untouched (3.7.51 sent Latin-1 bytes / '?')
  const char *t[] = {"Caf\xC3\xA9", "Gr\xC3\xB6\xC3\x9F" "e", "\xC5\x81\xC3\xB3" "d\xC5\xBA",
                     "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC",
                     "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82",
                     "It\xE2\x80\x99s bedtime\xE2\x80\xA6"};
  for (const char *s : t) {
    char out[CAT_LABEL_LEN];
    titleClean(out, sizeof(out), s);
    TEST_ASSERT_EQUAL_STRING(s, out);
  }
}

static void test_clean_nfd_untitled_and_controls() {
  char out[CAT_LABEL_LEN];
  titleClean(out, sizeof(out), "Cafe\xCC\x81");
  TEST_ASSERT_EQUAL_STRING("Caf\xC3\xA9", out);
  titleClean(out, sizeof(out), "");
  TEST_ASSERT_EQUAL_STRING("(untitled)", out);
  titleClean(out, sizeof(out), "   ");
  TEST_ASSERT_EQUAL_STRING("(untitled)", out);
  titleClean(out, sizeof(out), "\xE2\x80\x8B\xEF\xBB\xBF");   // only invisible characters
  TEST_ASSERT_EQUAL_STRING("(untitled)", out);
  titleClean(out, sizeof(out), nullptr);
  TEST_ASSERT_EQUAL_STRING("(untitled)", out);
  titleClean(out, sizeof(out), "Line1\nLine2");
  TEST_ASSERT_EQUAL_STRING("Line1 Line2", out);
}

static void test_row_label_keeps_date_for_the_longest_label() {
  // the longest stored label: 111 bytes of 2-byte letters (55 x "Ж" + "a")
  char label[CAT_LABEL_LEN];
  size_t o = 0;
  for (int i = 0; i < 55; i++) { label[o++] = (char)0xD0; label[o++] = (char)0x96; }
  label[o++] = 'a';
  label[o] = '\0';
  TEST_ASSERT_EQUAL_UINT(111, strlen(label));
  char out[144];   // main.cpp BrowseRows::labels
  titleRowLabel(out, sizeof(out), label, true, "02/12/26 07:30");
  TEST_ASSERT_EQUAL_UINT(2 + 111 + 3 + 3 + 14 + 3, strlen(out));
  TEST_ASSERT_EQUAL_UINT(CAT_LABEL_LEN - 1 + TITLE_ROW_EXTRA_BYTES, strlen(out));
  TEST_ASSERT_EQUAL_STRING(TAIL, out + strlen(out) - 23);
  // a buffer too small for the whole: the title is cut at a boundary, the date stays
  for (size_t n = 26; n < 144; n++) {
    char small[144];
    titleRowLabel(small, n, label, false, "02/12/26 07:30");
    TEST_ASSERT_TRUE(strlen(small) < n);
    TEST_ASSERT_TRUE(validUtf8(small));
    TEST_ASSERT_EQUAL_STRING(TAIL, small + strlen(small) - 23);
  }
}

static void test_arabic_titles() {
  // 3.7.56: Arabic stays logical and unshaped in the row label (the renderer
  // shapes + reorders); harakat are stripped, NFD hamza composes, ZWNJ stays.
  char out[144];
  titleRowLabel(out, sizeof(out), "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85 Noa 3", true, "02/12/26 07:30");   // سلام Noa 3
  TEST_ASSERT_EQUAL_STRING("* \xD8\xB3\xD9\x84\xD8\xA7\xD9\x85 Noa 3" TAIL, out);
  char t[CAT_LABEL_LEN];
  titleClean(t, sizeof(t), "\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92\xD8\xAD\xD9\x8E\xD8\xA8\xD9\x8B\xD8\xA7");   // مَرْحَبًا
  TEST_ASSERT_EQUAL_STRING("\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7", t);                             // مرحبا
  titleClean(t, sizeof(t), "\xD8\xA7\xD9\x94\xD9\x85\xD9\x8A");   // ا + hamza above + مي -> أمي
  TEST_ASSERT_EQUAL_STRING("\xD8\xA3\xD9\x85\xD9\x8A", t);
  titleClean(t, sizeof(t), "\xD9\x85\xDB\x8C\xE2\x80\x8C\xD8\xAE");   // می + ZWNJ + خ: kept
  TEST_ASSERT_EQUAL_STRING("\xD9\x85\xDB\x8C\xE2\x80\x8C\xD8\xAE", t);
  // only harakat reads as untitled
  titleClean(t, sizeof(t), "\xD9\x8E\xD9\x8B");
  TEST_ASSERT_EQUAL_STRING("(untitled)", t);
}

static void test_longest_arabic_row_fits_the_renderer() {
  // 111 bytes of Arabic (55 x beh + 'a'): shaped, every letter takes 3 bytes;
  // the renderer's shaping / visual buffers are 320 B (common-oled-util v1.8.0)
  char label[CAT_LABEL_LEN];
  size_t o = 0;
  for (int i = 0; i < 55; i++) { label[o++] = (char)0xD8; label[o++] = (char)0xA8; }
  label[o++] = 'a';
  label[o] = '\0';
  char row[144];
  titleRowLabel(row, sizeof(row), label, true, "02/12/26 07:30");
  char shaped[320], vis[320];
  size_t n = oledArabicShape(shaped, sizeof(shaped), row);
  TEST_ASSERT_EQUAL_UINT(2 + 55 * 3 + 1 + 23, n);
  bool rtl = false;
  size_t v = oledBidiVisual(vis, sizeof(vis), shaped, &rtl);
  TEST_ASSERT_TRUE(rtl);
  TEST_ASSERT_EQUAL_UINT(n - 6, v);   // the LRI / PDI (3 B each) drop out of the visual order
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_ascii_titles_unchanged);
  RUN_TEST(test_utf8_titles_kept);
  RUN_TEST(test_hebrew_titles);
  RUN_TEST(test_clean_nfd_untitled_and_controls);
  RUN_TEST(test_row_label_keeps_date_for_the_longest_label);
  RUN_TEST(test_arabic_titles);
  RUN_TEST(test_longest_arabic_row_fits_the_renderer);
  return UNITY_END();
}
