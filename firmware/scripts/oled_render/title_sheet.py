#!/usr/bin/env python3
"""Contact sheets of the 3.7.52 / 3.7.54 title renders (render.sh output PBMs).

    uv run -q --with pillow --with python-bidi python title_sheet.py <render_out> <outdir>

Per sample: one row = list | marquee frames | track menu | download, each
panel at 3x with a caption. Writes titles_<name>.png plus titles_all.png
(every Latin/Greek/Cyrillic sample stacked), titles_overview.png (the
all-samples list screens) and, 3.7.54, titles_he_all.png (the Hebrew samples:
list, marquee 1.4-8 s, menu, download) and titles_he_overview.png (the Hebrew
list screens + the 180-degree panel buffers). Captions show Hebrew in visual
order when python-bidi is installed (PIL itself draws logical order).
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFont

try:
    from bidi import get_display
except ImportError:  # captions only
    def get_display(s):
        return s

SCALE = 3
PAD = 8
CAP = 18


def pbm(path):
    tok = open(path).read().split()
    w, h = int(tok[1]), int(tok[2])
    bits = "".join(tok[3:])
    im = Image.new("RGB", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            px[x, y] = (235, 245, 255) if bits[y * w + x] == "1" else (0, 0, 0)
    im = im.resize((w * SCALE, h * SCALE), Image.NEAREST)
    framed = Image.new("RGB", (im.width + 2, im.height + 2), (90, 90, 90))
    framed.paste(im, (1, 1))
    return framed


def font(sz):
    for f in ("/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial.ttf"):
        if os.path.exists(f):
            return ImageFont.truetype(f, sz)
    return ImageFont.load_default()


def row_image(src, name, title, frames=(1400, 2600, 4200)):
    panels = [("list", f"title_{name}_list")]
    panels += [(f"marquee {t / 1000:.1f} s", f"title_{name}_marquee_{t:04d}") for t in frames]
    panels += [("track menu", f"title_{name}_menu"), ("download", f"title_{name}_download")]
    ims = [(c, pbm(os.path.join(src, f + ".pbm"))) for c, f in panels]
    pw, ph = ims[0][1].size
    W = PAD + len(ims) * (pw + PAD)
    H = CAP + 6 + CAP + ph + PAD
    out = Image.new("RGB", (W, H), (255, 255, 255))
    d = ImageDraw.Draw(out)
    d.text((PAD, 4), f"{name}:  {get_display(title)}", fill=(0, 0, 0), font=font(15))
    for i, (c, im) in enumerate(ims):
        x = PAD + i * (pw + PAD)
        d.text((x, CAP + 6), c, fill=(80, 80, 80), font=font(12))
        out.paste(im, (x, CAP + 6 + CAP))
    return out


def stack(images):
    W = max(i.width for i in images)
    H = sum(i.height for i in images)
    out = Image.new("RGB", (W, H), (255, 255, 255))
    y = 0
    for i in images:
        out.paste(i, (0, y))
        y += i.height
    return out


def overview(src, panels, path):
    ims = [(c, pbm(os.path.join(src, f + ".pbm"))) for c, f in panels]
    pw, ph = ims[0][1].size
    out = Image.new("RGB", (PAD + len(ims) * (pw + PAD), CAP + ph + PAD), (255, 255, 255))
    d = ImageDraw.Draw(out)
    for i, (c, im) in enumerate(ims):
        x = PAD + i * (pw + PAD)
        d.text((x, 2), c, fill=(80, 80, 80), font=font(12))
        out.paste(im, (x, CAP))
    out.save(path)


SAMPLES = [
    ("cafe", "Café"), ("grosse", "Größe"), ("lodz", "Łódź"), ("greek", "Ελληνικά"),
    ("russian", "Привет"), ("bedtime", "It’s bedtime…"),
    ("long_mixed", "Grandma’s story – Łódź, Ελληνικά & Привет: “The Little Prince” • Ch. 3"),
    ("cafe_nfd", "Cafe + U+0301 (decomposed) -> Café"), ("ascii", "Bedtime story 5 (ASCII, unchanged)"),
    ("fallback", "שלום 🙂 Shalom -- the emoji is outside the set: box"),
]
HEBREW = [
    ("he_laila_tov", "לילה טוב"), ("he_sipur_pil", "סיפור על פיל"), ("he_shalom_noa", "שלום Noa 3"),
    ("he_cafe_ivrit", "Café + עברית  (starts with Latin: a left-to-right line)"),
    ("he_long", "סבתא מספרת: הפיל הקטן שהלך לאיבוד ביער (פרק 2)"),
    ("he_niqqud", "שָׁלוֹם עֲלֵיכֶם  (niqqud stripped)"),
    ("he_punct", "צ׳יפס, ד״ר סוס ובית־ספר [3]"),
]
HE_FRAMES = (1400, 2600, 4200, 6000, 8000)
# 3.7.56: Arabic (shaped on the device, tall rows) + the Russian check
ARABIC = [
    ("ar_marhaba", "مرحبا"), ("ar_tusbih", "تصبح على خير"), ("ar_fil", "قصة الفيل الصغير"),
    ("ar_la", "لا  (lam-alef ligature)"), ("ar_salam_noa", "سلام Noa 3"),
    ("ar_long", "الأرنب الصغير يبحث عن بيته في الغابة (الجزء ٢)"),
    ("ar_mixed", "سلام שלום Hello 5  (Arabic + Hebrew + Latin)"),
    ("ar_latin_first", "Story 7: سلام  (starts with Latin: a left-to-right line)"),
    ("ar_persian", "می\u200cخواهم کتاب کوچک  (Persian, ZWNJ)"),
    ("ar_harakat", "مَرْحَبًا بِكُمْ  (harakat stripped)"),
]
RUSSIAN = [("ru_privet_mir", "Привет, мир")]


def main():
    src, dst = sys.argv[1], sys.argv[2]
    os.makedirs(dst, exist_ok=True)
    rows = []
    for name, title in SAMPLES:
        r = row_image(src, name, title)
        r.save(os.path.join(dst, f"titles_{name}.png"))
        rows.append(r)
    stack(rows).save(os.path.join(dst, "titles_all.png"))
    overview(src, [("all samples, row 1", "titles_all_list_a"), ("selected 5", "titles_all_list_b"),
                   ("selected 7 (long)", "titles_all_list_c"),
                   ("same, 180-degree panel buffer", "titles_all_list_c_rot180_panel")],
             os.path.join(dst, "titles_overview.png"))
    if os.path.exists(os.path.join(src, "titles_he_list_a.pbm")):
        rows = []
        for name, title in HEBREW:
            r = row_image(src, name, title, HE_FRAMES)
            r.save(os.path.join(dst, f"titles_{name}.png"))
            rows.append(r)
        stack(rows).save(os.path.join(dst, "titles_he_all.png"))
        overview(src, [("Hebrew list, row 1", "titles_he_list_a"), ("selected 5 (long)", "titles_he_list_b"),
                       ("selected 7", "titles_he_list_c"),
                       ("row 1, 180-degree panel buffer", "titles_he_list_a_rot180_panel"),
                       ("download, 180-degree panel", "title_he_long_download_rot180_panel")],
                 os.path.join(dst, "titles_he_overview.png"))
    if os.path.exists(os.path.join(src, "titles_ar_list_a.pbm")):
        rows = []
        for name, title in ARABIC:
            r = row_image(src, name, title, HE_FRAMES)
            r.save(os.path.join(dst, f"titles_{name}.png"))
            rows.append(r)
        stack(rows).save(os.path.join(dst, "titles_ar_all.png"))
        overview(src, [("Arabic list (tall rows), row 1", "titles_ar_list_a"),
                       ("window 3-6, selected 6", "titles_ar_list_b"),
                       ("window 6-9, no bar", "titles_ar_list_c"),
                       ("Latin window + 1 Arabic row", "titles_ar_mixed_window"),
                       ("row 1, 180-degree panel buffer", "titles_ar_list_a_rot180_panel"),
                       ("download, 180-degree panel", "title_ar_long_download_rot180_panel"),
                       ("menu, 180-degree panel", "title_ar_fil_menu_rot180_panel")],
                 os.path.join(dst, "titles_ar_overview.png"))
        for name, title in RUSSIAN:
            row_image(src, name, title, HE_FRAMES).save(os.path.join(dst, f"titles_{name}.png"))
    print("sheets in", dst)


if __name__ == "__main__":
    main()
