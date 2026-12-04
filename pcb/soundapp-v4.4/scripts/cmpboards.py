import pcbnew, sys
from pcbnew import ToMM
a = pcbnew.LoadBoard(sys.argv[1]); b = pcbnew.LoadBoard(sys.argv[2])
def fps(brd):
    d = {}
    for f in brd.GetFootprints():
        p = f.GetPosition()
        d.setdefault(f.GetReference(), []).append((round(ToMM(p.x), 3), round(ToMM(p.y), 3), round(f.GetOrientationDegrees(), 1), f.IsFlipped(), str(f.GetFPID().GetUniStringLibId())))
    return d
A, B = fps(a), fps(b)
moved = [r for r in A if r in B and sorted(A[r]) != sorted(B[r])]
print('footprints in both:', len([r for r in A if r in B]), 'moved/changed:', moved)
for r in moved: print('  ', r, A[r], '->', B[r])
print('removed:', sorted(set(A) - set(B)))
print('added:', sorted(set(B) - set(A)))
def edges(brd):
    out = []
    for d in brd.GetDrawings():
        if d.GetLayer() == pcbnew.Edge_Cuts:
            out.append((d.GetShapeStr() if hasattr(d, 'GetShapeStr') else d.GetClass(), round(ToMM(d.GetStart().x), 3), round(ToMM(d.GetStart().y), 3), round(ToMM(d.GetEnd().x), 3), round(ToMM(d.GetEnd().y), 3)))
    return sorted(out)
print('Edge.Cuts identical:', edges(a) == edges(b), len(edges(a)))
def holes(brd):
    out = []
    for f in brd.GetFootprints():
        for p in f.Pads():
            if p.GetDrillSize().x > 0:
                out.append((round(ToMM(p.GetPosition().x), 3), round(ToMM(p.GetPosition().y), 3), round(ToMM(p.GetDrillSize().x), 3), p.GetAttribute()))
    return sorted(out)
ha, hb = holes(a), holes(b)
print('pad holes v4.3', len(ha), 'v4.4', len(hb), 'identical:', ha == hb)
print('  only in v4.4:', sorted(set(hb) - set(ha)))
print('  only in v4.3:', sorted(set(ha) - set(hb)))
