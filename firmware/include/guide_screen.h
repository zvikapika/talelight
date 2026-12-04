#pragma once
// 3.7.48 (t_4d10d8d9, Zvika 2026-12-02): the guidance screen of a synced
// light with NO tales. Its home screen stays the light-page QR; a short
// press (knob click or touch tap) shows exactly these six rows for
// GUIDE_SCREEN_MS (activation_state.h), then the QR again:
//     Scan QR to
//     record new Tale
//     <blank>
//     Hold touch
//     for 5 seconds to
//     download tales
// Built-in 6x8 font, every row (the blank too) 8 px high: 6 x 8 = 48 px,
// drawLines() spreads the 16 spare px. Widest row "for 5 seconds to" = 16
// chars = 96 px. The panel's 180 deg setting (3.7.40) is applied by
// common_oled_util itself. Rows are pure (native-tested, test_guide_screen);
// the drawing goes through drawLines() on the device and in the render
// harness (scripts/oled_render).

static const int GUIDE_LINES = 6;

struct GuideText {
  const char *line[GUIDE_LINES];   // " " = a blank row (keeps the 8 px row height)
};

void guideBuildText(GuideText &t);

#if defined(ARDUINO) || defined(OLED_RENDER_HARNESS)
// Draw it. Returns false if a line clipped (drawLines()).
bool drawGuideScreen();
#endif
