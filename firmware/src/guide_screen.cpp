#include "guide_screen.h"

void guideBuildText(GuideText &t) {
  t.line[0] = "Scan QR to";
  t.line[1] = "record new Tale";
  t.line[2] = " ";
  t.line[3] = "Hold touch";
  t.line[4] = "for 5 seconds to";
  t.line[5] = "download tales";
}

#if defined(ARDUINO) || defined(OLED_RENDER_HARNESS)
#include <common_oled_util.h>

bool drawGuideScreen() {
  GuideText t;
  guideBuildText(t);
  OledTextLine lines[GUIDE_LINES];
  for (int i = 0; i < GUIDE_LINES; i++) lines[i] = {t.line[i], OLED_FONT_SMALL, true};
  return drawLines(lines, GUIDE_LINES);
}
#endif
