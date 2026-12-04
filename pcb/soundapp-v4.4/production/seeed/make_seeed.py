"""Seeed Fusion PCBA files for soundapp v4.4, built from the JLC production set.

BOM: Seeed's template (Designator, Manufacturer Part Number or Seeed SKU, Qty, Link). Same parts and refs
as production/bom.csv (DNP parts excluded); MPNs come from scripts/jlc_parts_v4.4.csv; Link = LCSC page.
CPL: KiCad's own centroid export (kicad-cli pcb export pos), NOT the JLC CPL, whose rotations carry
JLC/EasyEDA footprint offsets. Filtered to the BOM's refs.
"""
import csv, io, sys, zipfile, pathlib

HERE = pathlib.Path(__file__).resolve().parent
V = HERE.parent.parent
OUT = HERE

bom_rows = list(csv.DictReader(io.open(V / "production/bom.csv", encoding="utf-8-sig")))
parts = {r["lcsc"]: r for r in csv.DictReader(io.open(V / "scripts/jlc_parts_v4.4.csv", encoding="utf-8-sig"))}

out, refs_all = [], []
for r in bom_rows:
    refs = [x.strip() for x in r["Designator"].split(",")]
    lcsc = r["LCSC Part #"].strip()
    p = parts[lcsc]
    assert int(r["Quantity"]) == len(refs), r
    assert sorted(x.strip() for x in p["refs"].split(",")) == sorted(refs), (r, p["refs"])
    refs_sorted = sorted(refs, key=lambda s: (s.rstrip("0123456789"), int(s[len(s.rstrip("0123456789")):])))
    out.append([",".join(refs_sorted), p["mpn"].strip(), len(refs), f"https://www.lcsc.com/product-detail/{lcsc}.html",
                r["Value"], r["Footprint"], lcsc])
    refs_all += refs

hdr = ["Designator", "MPN/Seeed SKU", "Qty", "Link"]  # header exactly as in Seeed's 2018.xlsx template
with open(OUT / "soundapp-v4.4_seeed_bom.csv", "w", newline="") as f:
    w = csv.writer(f)
    w.writerow(hdr)
    for row in out:
        w.writerow(row[:4])
# reference copy with value/footprint/LCSC (NOT for upload)
with open(OUT / "soundapp-v4.4_bom_reference.csv", "w", newline="") as f:
    w = csv.writer(f)
    w.writerow(hdr + ["Value", "Footprint", "LCSC"])
    w.writerows(out)
try:
    from openpyxl import Workbook
    wb = Workbook(); ws = wb.active; ws.title = "BOM"
    ws.append(hdr)
    for row in out:
        ws.append(row[:4])
    for col, wdt in zip("ABCD", (40, 34, 6, 50)):
        ws.column_dimensions[col].width = wdt
    wb.save(OUT / "soundapp-v4.4_seeed_bom.xlsx")
except ImportError:
    print("openpyxl missing: no xlsx")

# CPL
pos = list(csv.DictReader(open(sys.argv[1])))
want = set(refs_all)
cpl = [p for p in pos if p["Ref"] in want]
missing = want - {p["Ref"] for p in cpl}
assert not missing, missing
with open(OUT / "soundapp-v4.4_seeed_cpl.csv", "w", newline="") as f:
    w = csv.writer(f)
    w.writerow(["Designator", "Mid X", "Mid Y", "Layer", "Rotation"])
    for p in sorted(cpl, key=lambda p: (p["Ref"].rstrip("0123456789"), int(p["Ref"][len(p["Ref"].rstrip("0123456789")):]))):
        w.writerow([p["Ref"], f'{float(p["PosX"]):.4f}', f'{float(p["PosY"]):.4f}',
                    "Top" if p["Side"] == "top" else "Bottom", f'{float(p["Rot"]) % 360:g}'])

# gerber zip
z = OUT / "soundapp-v4.4_gerber.zip"
with zipfile.ZipFile(z, "w", zipfile.ZIP_DEFLATED) as zf:
    for g in sorted((OUT / "gerber").iterdir()):
        if g.suffix in (".gbrjob",) or g.name.endswith("drl_map.gbr"):
            continue
        zf.write(g, g.name)
print(f"BOM lines {len(out)}, placements {len(refs_all)}, CPL rows {len(cpl)}, sides {sorted({p['Side'] for p in cpl})}")
print("zip:", [n for n in zipfile.ZipFile(z).namelist()])
