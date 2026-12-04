import json, math, csv, sys, pcbnew
from pcbnew import ToMM
FP = {'C351410': 'ee/fp_136db59d42184a44ac8441e35d752b13.json', 'C2830320': 'ee/fp_ebc5370dc87d4461ad5320a48450ab14.json',
      'C316043': 'ee/fp_01b35224aec74fefb5722571feab7f7c.json'}
def jlc_pads(path):
    ds = json.load(open(path))['result']['dataStr']
    out = {}
    for line in ds.split('\n'):
        if line.startswith('["PAD"'):
            a = json.loads(line)
            out[a[5]] = (a[6] * 0.0254, a[7] * 0.0254)
    return out
pos = {r['Designator']: r for r in csv.DictReader(open(sys.argv[2], encoding='utf-8-sig'))}
b = pcbnew.LoadBoard(sys.argv[1])
for ref in sys.argv[3].split(','):
    fp = b.FindFootprintByReference(ref)
    lcsc = fp.GetFieldText('LCSC Part #')
    jp = jlc_pads(FP[lcsc])
    r = pos[ref]; rot = math.radians(float(r['Rotation'])); mx, my = float(r['Mid X']), float(r['Mid Y'])
    worst = 0
    for p in fp.Pads():
        n = p.GetNumber()
        if n == "": continue
        kx, ky = ToMM(p.GetPosition().x), -ToMM(p.GetPosition().y)
        x, y = jp[n]
        jx = mx + x * math.cos(rot) - y * math.sin(rot)
        jy = my + x * math.sin(rot) + y * math.cos(rot)
        d = math.hypot(jx - kx, jy - ky)
        worst = max(worst, d)
    print(f'{ref} {lcsc} CPL rot {r["Rotation"]}: worst pad-number offset {worst:.3f} mm')
