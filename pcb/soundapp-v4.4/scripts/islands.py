import pcbnew, sys
from pcbnew import ToMM
b = pcbnew.LoadBoard(sys.argv[1])
for z in b.Zones():
    if z.GetIsRuleArea() or z.GetNetname() != '':
        continue
    for layer in z.GetLayerSet().Seq():
        polys = z.GetFilledPolysList(layer)
        for i in range(polys.OutlineCount()):
            o = polys.Outline(i)
            bb = o.BBox()
            print(b.GetLayerName(layer), 'island', i, 'area mm2 %.2f' % (o.Area() / 1e12), 'bbox (%.2f,%.2f)-(%.2f,%.2f)' % (ToMM(bb.GetLeft()), ToMM(bb.GetTop()), ToMM(bb.GetRight()), ToMM(bb.GetBottom())))
