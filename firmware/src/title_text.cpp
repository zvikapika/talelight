#include "title_text.h"
#include "oled_text.h"   // exmachina-common-oled-util v1.6.0+ (pure, no Arduino)

#include <string.h>

// 3.7.54: the date goes between LRI (U+2066) and PDI (U+2069): a
// left-to-right isolate, so in a Hebrew (right-to-left) row it stays one
// "dd/mm/yy hh:mm" unit at the row's end. Without it the bidi algorithm puts
// the time left of the date ("07:30 02/12/26"). Both are zero-width and
// drawn as nothing (common-oled-util v1.7.0), so LTR rows look as before.
static const char kLri[] = "\xE2\x81\xA6";
static const char kPdi[] = "\xE2\x81\xA9";

size_t titleClean(char *dst, size_t n, const char *label) {
  if (!dst || n == 0) return 0;
  size_t len = oledUtf8Clean(dst, n, label ? label : "");
  // a title of only spaces reads as untitled too
  size_t i = 0;
  while (i < len && dst[i] == ' ') i++;
  if (i == len) len = oledUtf8Copy(dst, n, "(untitled)");
  return len;
}

void titleRowLabel(char *out, size_t n, const char *label, bool pinned, const char *dateStr) {
  if (!out || n == 0) return;
  const char *pre = pinned ? "* " : "";
  const char *sep = " - ";
  const char *date = dateStr ? dateStr : "";
  const size_t tail = strlen(sep) + strlen(kLri) + strlen(date) + strlen(kPdi);
  size_t fixed = strlen(pre) + tail;
  out[0] = '\0';
  if (fixed + 1 >= n) {   // can't fit the date: title only
    titleClean(out, n, label);
    return;
  }
  size_t o = oledUtf8Copy(out, n, pre);
  o += titleClean(out + o, n - o - tail, label);
  const char *parts[] = {sep, kLri, date, kPdi};
  for (const char *p : parts) {
    memcpy(out + o, p, strlen(p));
    o += strlen(p);
  }
  out[o] = '\0';
}
