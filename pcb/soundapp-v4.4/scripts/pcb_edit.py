import pcbnew, sys, os, re, math
import xml.etree.ElementTree as ET
from pcbnew import VECTOR2I, FromMM as MM, ToMM

BRD = 'repo/soundapp/v4.4/soundapp-v4.4.kicad_pcb'
FPLIB = os.path.expanduser('~/Applications/KiCad/KiCad.app/Contents/SharedSupport/footprints')
b = pcbnew.LoadBoard(BRD)
NETS = b.GetNetInfo()

# ------------------------------------------------------------------ netlist
root = ET.parse('out/net.xml').getroot()
COMP = {}
for c in root.find('components'):
    ref = c.get('ref')
    fields = {f.get('name'): (f.text or '') for f in c.find('fields')} if c.find('fields') is not None else {}
    COMP[ref] = dict(value=c.findtext('value'), fp=c.findtext('footprint'), tstamp=c.findtext('tstamps').split()[0], fields=fields)
PINNET = {}
for n in root.find('nets'):
    for x in n.findall('node'):
        PINNET[(x.get('ref'), x.get('pin'))] = n.get('name')

def net(name):
    ni = b.FindNet(name)
    if ni is None:
        ni = pcbnew.NETINFO_ITEM(b, name)
        b.Add(ni)
    return ni

def P(x, y):
    return VECTOR2I(MM(x), MM(y))

# ------------------------------------------------------------------ helpers
removed = []
def remove_tracks(pred):
    kill = [t for t in b.GetTracks() if pred(t)]
    for t in kill:
        removed.append((t.GetClass(), t.GetNetname(), ToMM(t.GetStart().x), ToMM(t.GetStart().y), ToMM(t.GetEnd().x), ToMM(t.GetEnd().y)))
        b.Remove(t)
    return len(kill)

def near(a, x, y, tol=0.02):
    return abs(ToMM(a.x) - x) < tol and abs(ToMM(a.y) - y) < tol

def seg_is(t, x1, y1, x2, y2, layer=None):
    if t.GetClass() != 'PCB_TRACK':
        return False
    if layer is not None and t.GetLayer() != layer:
        return False
    s, e = t.GetStart(), t.GetEnd()
    return (near(s, x1, y1) and near(e, x2, y2)) or (near(s, x2, y2) and near(e, x1, y1))

def via_is(t, x, y):
    return t.GetClass() == 'PCB_VIA' and near(t.GetPosition(), x, y)

def track(pts, w, netname, layer=pcbnew.F_Cu):
    for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
        t = pcbnew.PCB_TRACK(b)
        t.SetStart(P(x1, y1)); t.SetEnd(P(x2, y2))
        t.SetWidth(MM(w)); t.SetLayer(layer); t.SetNet(net(netname))
        b.Add(t)

def via(x, y, netname, d=0.6, drill=0.3):
    v = pcbnew.PCB_VIA(b)
    v.SetPosition(P(x, y)); v.SetWidth(MM(d)); v.SetDrill(MM(drill))
    v.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu); v.SetNet(net(netname))
    b.Add(v)

def sibling_field_layer(name):
    return pcbnew.F_Fab

def add_fp(ref, x, y, rot, lib=None, name=None, bottom=False):
    c = COMP[ref]
    fpid = c['fp'] if lib is None else '%s:%s' % (lib, name)
    lib_, name_ = fpid.split(':')
    fp = pcbnew.FootprintLoad(os.path.join('repo/soundapp/v4.4' if lib_ == 'soundapp' else FPLIB, lib_ + '.pretty'), name_)
    fp.SetFPID(pcbnew.LIB_ID(lib_, name_))
    fp.SetReference(ref)
    fp.SetValue(c['value'])
    fp.SetPath(pcbnew.KIID_PATH('/' + c['tstamp']))
    fp.SetSheetname('/')
    fp.SetSheetfile('soundapp-v4.4.kicad_sch')
    b.Add(fp)
    fp.SetPosition(P(x, y))
    fp.SetOrientationDegrees(rot)
    for k, v in c['fields'].items():
        if k in ('Footprint', 'Datasheet'):
            continue
        if k == 'Description':
            fp.SetField(k, v); fp.GetField(k).SetVisible(False)
            continue
        fp.SetField(k, v)
        f = fp.GetField(k)
        f.SetVisible(False); f.SetLayer(pcbnew.F_Fab)
    if bottom:
        fp.Flip(fp.GetPosition(), pcbnew.FLIP_DIRECTION_LEFT_RIGHT)
    for pad in fp.Pads():
        key = (ref, pad.GetNumber())
        if key in PINNET:
            pad.SetNet(net(PINNET[key]))
    # silk ref: 1.0 mm / 0.15
    rf = fp.Reference()
    rf.SetTextSize(VECTOR2I(MM(1.0), MM(1.0))); rf.SetTextThickness(MM(0.15))
    fp.Value().SetLayer(pcbnew.B_Fab if bottom else pcbnew.F_Fab)
    return fp

def padpos(ref, num):
    fp = b.FindFootprintByReference(ref)
    for p in fp.Pads():
        if p.GetNumber() == num:
            q = p.GetPosition()
            return (round(ToMM(q.x), 4), round(ToMM(q.y), 4))
    raise KeyError((ref, num))

def setval(ref, value):
    fp = b.FindFootprintByReference(ref)
    c = COMP[ref]
    fp.SetValue(c['value'])
    fp.SetField('LCSC Part #', c['fields']['LCSC Part #'])

# ================================================================== 0. values / fields
for r in ('R1', 'R17', 'R18', 'C13', 'C14'):
    setval(r, None)

# ================================================================== 1. Q1 base pull-down R23
add_fp('R23', 145.3, 55.5, 90)                       # pad1 (base) bottom, pad2 (GND) top
x1, y1 = padpos('R23', '1'); x2, y2 = padpos('R23', '2')
assert y1 > y2
track([(x1, y1), (147.55, y1), (147.55, 56.44)], 0.25, 'Net-(Q1-B)')
via(144.0, y2, 'GND')
track([(x2, y2), (144.0, y2)], 0.3, 'GND')

# ================================================================== 2. cell protection
# J2.1 leaves GND
j2 = b.FindFootprintByReference('J2')
for p in j2.Pads():
    if p.GetNumber() == '1':
        p.SetNet(net('/BAT_N'))
QX, UX, CX = 131.0, 135.2, 138.6     # Q5, U5 centres; C16/R24 column
add_fp('Q5', QX, 70.0, 0)
add_fp('U5', UX, 70.0, 0)
add_fp('C16', CX, 70.0, 90)          # pad1 (U5-VCC) bottom, pad2 (BAT_N) top
add_fp('R24', CX, 73.3, 90)          # pad1 (VBAT) bottom, pad2 (U5-VCC) top
add_fp('R25', UX, 73.6, 270)         # pad1 (VM) top, pad2 (GND) bottom
assert padpos('C16', '1')[1] > padpos('C16', '2')[1]
assert padpos('R24', '1')[1] > padpos('R24', '2')[1]
assert padpos('R25', '1')[1] < padpos('R25', '2')[1]
q = {n: padpos('Q5', n) for n in '123456'}
u = {n: padpos('U5', n) for n in '123456'}
# B- : J2.1 -> B.Cu -> via -> Q5 S1
track([(129.1, 52.7), (124.0, 57.8), (124.0, 62.3), (126.8, 65.1), (126.8, 67.5)], 1.0, '/BAT_N', pcbnew.B_Cu)
via(126.8, 67.5, '/BAT_N', 0.8, 0.4)
track([(126.8, 67.5), (q['1'][0], 68.0), q['1']], 0.8, '/BAT_N')
track([(q['1'][0], 68.0), (q['1'][0] + 0.3, 67.7), (u['6'][0], 67.7), u['6']], 0.3, '/BAT_N')
c16b = padpos('C16', '2')
track([u['6'], (c16b[0], u['6'][1])], 0.3, '/BAT_N')
# gate drive
track([q['6'], u['1']], 0.25, '/PROT_OD')
track([q['4'], u['3']], 0.25, '/PROT_OC')
# common drain (thermal / same net)
track([q['2'], q['5']], 0.4, '/PROT_D')
# P- (GND): Q5 S2 -> J5.1 + via
track([q['3'], (128.6, 71.54), (125.0, 71.54)], 0.8, 'GND')
track([q['3'], (128.6, 72.5)], 0.8, 'GND')
via(128.6, 72.5, 'GND', 0.8, 0.4)
# VM -> R25 -> GND
r25a = padpos('R25', '1'); r25b = padpos('R25', '2')
track([u['2'], (UX, u['2'][1]), r25a], 0.25, 'Net-(U5-CS)')
via(UX - 1.4, r25b[1], 'GND')
track([r25b, (UX - 1.4, r25b[1])], 0.3, 'GND')
# VCC node: U5.5 -> C16.1 -> R24.2
c16a = padpos('C16', '1'); r24a = padpos('R24', '1'); r24b = padpos('R24', '2')
track([u['5'], (CX - 0.9, u['5'][1]), c16a], 0.25, 'Net-(U5-VCC)')
track([c16a, r24b], 0.25, 'Net-(U5-VCC)')
# VBAT: R24.1 -> via -> B.Cu -> J14.16
via(CX, 75.5, '/VBAT')
track([r24a, (CX, 75.5)], 0.3, '/VBAT')
track([(129.99, 62.09), (129.99, 65.0), (CX, 65.0 + CX - 129.99), (CX, 75.5)], 0.5, '/VBAT', pcbnew.B_Cu)

# SCL re-route (frees the protection area)
n = remove_tracks(lambda t: seg_is(t, 124.5, 76.38, 133.62, 76.38) or seg_is(t, 133.62, 76.38, 142.69, 67.31))
assert n == 2, n
track([(124.5, 76.38), (140.5, 76.38), (142.69, 74.19), (142.69, 67.31)], 0.25, '/I2C_SCL')

# ================================================================== 3. ESD + touch series R
# split GPIO15 at R26
n = remove_tracks(lambda t: seg_is(t, 130.5, 87.5, 124.0, 87.5))
assert n == 1
add_fp('R26', 128.5, 87.7, 180)      # pad1 (GPIO15) right, pad2 (TOUCH_PAD) left
r26a = padpos('R26', '1'); r26b = padpos('R26', '2')
assert r26a[0] > r26b[0]
track([(130.5, 87.5), r26a], 0.25, '/GPIO15')
track([r26b, (124.0, 87.5)], 0.25, '/TOUCH_PAD')
for t in b.GetTracks():
    if seg_is(t, 124.0, 87.5, 121.0, 90.5):
        t.SetNet(net('/TOUCH_PAD'))
j12 = b.FindFootprintByReference('J12')
for p in j12.Pads():
    p.SetNet(net('/TOUCH_PAD'))

def tvs(ref, x, y, rot, sig_to, gnd_via, sig_pts=None, gnd_pts=None):
    add_fp(ref, x, y, rot)
    g = padpos(ref, '1'); s = padpos(ref, '2')
    signet = PINNET[(ref, '2')]
    track([s] + (sig_pts or []) + [sig_to], 0.25, signet)
    via(gnd_via[0], gnd_via[1], 'GND')
    track([g] + (gnd_pts or []) + [gnd_via], 0.3, 'GND')
    return g, s

tvs('D3', 121.0, 87.9, 270, (121.0, 90.5), (121.0, 86.6))            # TOUCH_PAD at J12
tvs('D10', 133.65, 65.6, 0, (134.0, 66.5), (132.4, 65.6))           # NEOPIXEL (J5.3 side of R11)
tvs('D9', 128.0, 77.65, 180, (127.65, 76.38), (129.2, 77.65))       # I2C_SCL
tvs('D8', 128.0, 80.0, 180, (127.65, 78.92), (129.2, 80.0))         # I2C_SDA
tvs('D6', 149.0, 89.3, 180, (148.0, 89.3), (150.2, 89.3))           # ENC_A
tvs('D7', 153.85, 90.5, 180, (152.85, 90.5), (155.05, 90.5))        # ENC_B
tvs('D5', 158.9, 68.9, 0, (160.69, 69.0), (157.3, 68.9))           # BTN (GPIO39)
add_fp('D4', 158.5, 70.95, 270)                                      # SW (GPIO34)
g, s = padpos('D4', '1'), padpos('D4', '2')
assert g[1] < s[1]
track([s, (159.3, 71.9)], 0.25, '/SW')
track([g, (157.3, 69.4), (157.3, 68.9)], 0.3, 'GND')

# ================================================================== 4. JP1-JP4 -> 0R 0805 (JP2/JP3/JP4 top, JP1 bottom DNP)
for jp in ('JP1', 'JP2', 'JP3', 'JP4'):
    b.Remove(b.FindFootprintByReference(jp))
n = remove_tracks(lambda t: seg_is(t, 162.51, 71.6, 163.6, 70.6) or via_is(t, 163.6, 70.6) or seg_is(t, 163.6, 70.6, 163.07, 70.08)
                  or seg_is(t, 163.07, 70.08, 163.07, 68.7)
                  or seg_is(t, 162.51, 69.0, 162.6, 66.7) or via_is(t, 162.6, 66.7) or seg_is(t, 162.6, 66.7, 163.07, 66.22)
                  or seg_is(t, 163.07, 66.22, 163.07, 64.7)
                  or seg_is(t, 170.93, 60.17, 170.93, 64.7)
                  or seg_is(t, 164.93, 64.7, 164.93, 68.7)
                  or seg_is(t, 169.07, 64.7, 169.07, 68.7) or seg_is(t, 169.07, 63.08, 169.07, 64.7) or seg_is(t, 168.09, 62.09, 169.07, 63.08)
                  or seg_is(t, 172.2, 56.46, 172.2, 68.0) or seg_is(t, 172.2, 68.0, 171.5, 68.7) or seg_is(t, 171.5, 68.7, 170.93, 68.7)
                  or seg_is(t, 168.95, 56.46, 172.2, 56.46))
print('jumper items removed', n); [print('  ', r) for r in removed[-n:]]
assert n >= 15, n
add_fp('JP4', 165.2, 69.0, 180)      # pad1 GND right, pad2 JP4-B left
add_fp('JP2', 165.2, 71.6, 180)
add_fp('JP3', 167.3, 64.9, 0)        # pad1 JP3-A left, pad2 VCC right (straight under J14.1)
add_fp('JP1', 170.3, 55.2, 90, bottom=True)
for jp in ('JP1', 'JP2', 'JP4'):
    b.FindFootprintByReference(jp).SetDNP(True)
for jp, rpad in (('JP4', (162.51, 69.0)), ('JP2', (162.51, 71.6))):
    a, g = padpos(jp, '2'), padpos(jp, '1')
    assert a[0] < g[0]
    track([rpad, a], 0.25, PINNET[(jp, '2')])
    via(167.3, g[1], 'GND')
    track([g, (167.3, g[1])], 0.3, 'GND')
# JP3: R10.2 -> (existing F.Cu + via 170.1,59.35) -> B.Cu under the J14 row -> via -> JP3.1 ; JP3.2 -> J14.1 (VCC)
a, v = padpos('JP3', '1'), padpos('JP3', '2')
assert a[0] < v[0]
track([(170.93, 60.17), (170.93, 63.7), (165.6, 63.7), (165.3, 64.0)], 0.25, 'Net-(JP3-A)', pcbnew.B_Cu)
via(165.3, 64.0, 'Net-(JP3-A)')
track([(165.3, 64.0), a], 0.25, 'Net-(JP3-A)')
track([(168.09, 62.09), v], 0.4, 'VCC')
# JP1 (bottom, DNP): JP1-A via (168.95,56.46) -> pad 1 ; pad 2 -> J22.2 (VCC)
a, v = padpos('JP1', '1'), padpos('JP1', '2')
print('JP1 pads', a, v)
if a[1] < v[1]:
    b.FindFootprintByReference('JP1').SetOrientationDegrees(b.FindFootprintByReference('JP1').GetOrientationDegrees() + 180)
    a, v = padpos('JP1', '1'), padpos('JP1', '2')
assert a[1] > v[1]
track([(168.95, 56.46), (a[0], 56.46), a], 0.25, 'Net-(JP1-A)', pcbnew.B_Cu)
track([v, (169.55, 52.5)], 0.4, 'VCC', pcbnew.B_Cu)

# ================================================================== 5. amp output nets get names (/OUTL_P ...)
for old, new in (('Net-(J3-Pin_1)', '/OUTL_P'), ('Net-(J3-Pin_2)', '/OUTL_N'), ('Net-(J4-Pin_1)', '/OUTR_N'), ('Net-(J4-Pin_2)', '/OUTR_P')):
    on = b.FindNet(old)
    assert on is not None, old
    nn = net(new)
    for t in b.GetTracks():
        if t.GetNetCode() == on.GetNetCode():
            t.SetNet(nn)
    for fp in b.GetFootprints():
        for p in fp.Pads():
            if p.GetNetCode() == on.GetNetCode():
                p.SetNet(nn)

# ================================================================== 6. test points (bottom)
TP = {  # ref: (x, y, stub-to or None, label offset (dx, dy), label angle)
    'TP1': (129.99, 65.0, None, (0, 1.7), 0),
    'TP2': (124.0, 57.8, None, (-3.5, 0), 0),
    'TP3': (113.5, 91.0, (113.5, 93.46), (3.4, -1.6), 0),
    'TP4': (169.55, 49.9, (169.55, 52.5), (-3.0, 0), 0),
    'TP5': (148.5, 97.93, (146.69, 97.93), (0, 4.5), 0),
    'TP6': (133.0, 58.3, None, (0, 1.7), 0),
    'TP7': (155.6, 76.9, None, (0, 1.7), 0),
    'TP8': (141.4, 101.63, (138.98, 101.63), (0, 1.7), 0),
    'TP9': (130.73, 92.7, (130.73, 90.19), (0, 2.6), 90),
    'TP10': (133.27, 92.7, (133.27, 90.19), (0, 2.6), 90),
    'TP11': (135.81, 92.7, (135.81, 90.19), (0, 2.6), 90),
    'TP12': (145.23, 65.6, None, (0, 1.7), 0),
    'TP13': (157.3, 101.25, (160.0, 101.25), (-3.7, 0), 0),
    'TP14': (157.3, 103.75, (160.0, 103.75), (-3.7, 0), 0),
    'TP15': (157.3, 92.46, (160.0, 92.46), (-3.7, 0), 0),
    'TP16': (157.3, 94.96, (160.0, 94.96), (-3.7, 0), 0),
    'TP17': (169.5, 114.0, None, (0, 1.7), 0),
    'TP18': (157.3, 98.1, None, (-2.4, 0), 0),
}
via(169.5, 114.0, '/VDD_AMP')
for ref, (x, y, stub, (dx, dy), ang) in TP.items():
    fp = add_fp(ref, x, y, 0, bottom=True)
    netname = PINNET[(ref, '1')]
    if stub:
        track([(x, y), stub], 0.4, netname, pcbnew.B_Cu)
    fp.Reference().SetVisible(False)
    v = fp.Value()
    v.SetLayer(pcbnew.B_SilkS); v.SetVisible(True)
    v.SetTextSize(VECTOR2I(MM(1.0), MM(1.0))); v.SetTextThickness(MM(0.15))
    v.SetPosition(P(x + dx, y + dy)); v.SetTextAngleDegrees(ang)
    v.SetMirrored(True)

# ================================================================== 7. silkscreen
for d in list(b.GetDrawings()):
    if d.GetClass() != 'PCB_TEXT':
        continue
    tx = d.GetText()
    if tx == 'AudioApp 4.3':
        d.SetText('AudioApp 4.4')
    elif tx == 'WS2812':
        d.SetPosition(P(130.0, 75.2)); d.SetTextSize(VECTOR2I(MM(1.0), MM(1.0))); d.SetTextThickness(MM(0.15))
    elif tx == 'I2C':
        d.SetPosition(P(132.3, 81.3))
    elif tx == 'TOUCH':
        d.SetPosition(P(117.4, 89.3)); d.SetTextSize(VECTOR2I(MM(1.0), MM(1.0))); d.SetTextThickness(MM(0.15))
    elif tx in ('GPIO15', '+\n\n-'):
        d.SetTextSize(VECTOR2I(MM(1.0), MM(1.0))); d.SetTextThickness(MM(0.15))
    elif tx in ('BTN39 DN', 'SW34 DN', 'bridge ONE per pin', 'SW34 UP', 'BTN39 UP'):
        b.Remove(d)

def silk(textv, x, y, layer=pcbnew.F_SilkS, h=1.0, th=0.15, ang=0, mirrored=False, just=None):
    t = pcbnew.PCB_TEXT(b)
    t.SetText(textv); t.SetLayer(layer); t.SetPosition(P(x, y))
    t.SetTextSize(VECTOR2I(MM(h), MM(h))); t.SetTextThickness(MM(th)); t.SetTextAngleDegrees(ang)
    if mirrored:
        t.SetMirrored(True)
    b.Add(t)
    return t
# speaker polarity (J3: + = pin 1; J4: + = pin 2, inherited from v4.2)
silk('+', 153.8, 101.25, h=1.2, th=0.2); silk('-', 153.8, 103.75, h=1.2, th=0.2)
silk('+', 153.8, 94.96, h=1.2, th=0.2); silk('-', 153.8, 92.46, h=1.2, th=0.2)
# jumper legend (bottom, where the solder jumpers were)
silk('JP2/JP3/JP4 = 0R on top\nJP3 fitted: BTN39 UP\nJP2/JP4 open (DNP)', 166.0, 66.5, pcbnew.B_SilkS, mirrored=True)
silk('JP1 SW34 UP\n0R, DNP', 174.4, 58.6, pcbnew.B_SilkS, mirrored=True)
for ref in ('J12',):
    rf = b.FindFootprintByReference(ref).Reference()
    rf.SetTextSize(VECTOR2I(MM(1.0), MM(1.0))); rf.SetTextThickness(MM(0.15))

# ---- silk placement (bbox based, independent of justification)
def bb_move(item, left=None, cx=None, cy=None):
    bb = item.GetBoundingBox()
    dx = 0; dy = 0
    if left is not None: dx = MM(left) - bb.GetLeft()
    if cx is not None: dx = MM(cx) - bb.GetCenter().x
    if cy is not None: dy = MM(cy) - bb.GetCenter().y
    item.Move(VECTOR2I(int(dx), int(dy)))
for d in b.GetDrawings():
    if d.GetClass() != 'PCB_TEXT':
        continue
    tx = d.GetText()
    if tx == 'WS2812': bb_move(d, left=134.6, cy=64.25)
    elif tx == 'I2C': bb_move(d, left=131.6, cy=81.9)
    elif tx == 'TOUCH': bb_move(d, left=115.0, cy=88.15)
    elif tx == 'GPIO15': bb_move(d, left=122.4, cy=92.65)
def ref_at(ref, cx, cy, ang=None):
    f = b.FindFootprintByReference(ref).Reference()
    if ang is not None: f.SetTextAngleDegrees(ang)
    bb_move(f, cx=cx, cy=cy)
ref_at('C16', CX + 1.45, 70.0, 90)
ref_at('R24', CX + 1.6, 73.3, 90)
ref_at('R25', UX - 1.6, 73.9, 90)
ref_at('Q5', QX, 67.0, 0)
ref_at('U5', 134.0, 67.0, 0)
ref_at('D10', 131.2, 65.6, 0)
ref_at('D9', 130.9, 77.65, 0)
ref_at('D8', 130.9, 80.0, 0)
ref_at('D3', 122.9, 87.6, 0)
ref_at('D6', 146.6, 89.3, 0)
ref_at('D4', 156.9, 71.9, 0)
ref_at('JP3', 163.9, 64.9, 0)
ref_at('JP4', 165.2, 67.35, 0)
ref_at('JP2', 165.2, 73.4, 0)
ref_at('Q1', 148.5, 52.95, 0)
for f in b.GetFootprints():
    if f.GetReference() == 'REF**':
        f.Reference().SetVisible(False)      # mounting-hole 'REF**' silk (v4.3 cosmetic)
b.FindFootprintByReference('R26').Reference().SetVisible(False)

# ================================================================== 8. B.Cu: keep the v4.2 no-pour pockets; add one per new no-net island
def keepout_rect(x0, y0, x1, y1, name):
    z = pcbnew.ZONE(b)
    z.SetIsRuleArea(True)
    z.SetDoNotAllowZoneFills(True)
    z.SetDoNotAllowTracks(False); z.SetDoNotAllowVias(False); z.SetDoNotAllowPads(False); z.SetDoNotAllowFootprints(False)
    z.SetLayer(pcbnew.B_Cu)
    z.SetZoneName(name)
    o = z.Outline()
    o.NewOutline()
    for x, y in ((x0, y0), (x1, y0), (x1, y1), (x0, y1)):
        o.Append(MM(x), MM(y))
    b.Add(z)

for it in range(4):
    pcbnew.ZONE_FILLER(b).Fill(b.Zones())
    isl = []
    for z in b.Zones():
        if z.GetIsRuleArea() or z.GetNetname() != '' or not z.IsOnLayer(pcbnew.B_Cu):
            continue
        polys = z.GetFilledPolysList(pcbnew.B_Cu)
        for i in range(polys.OutlineCount()):
            bb = polys.Outline(i).BBox()
            isl.append((ToMM(bb.GetLeft()), ToMM(bb.GetTop()), ToMM(bb.GetRight()), ToMM(bb.GetBottom())))
    print('fill pass', it, 'no-net islands', [tuple(round(v, 2) for v in r) for r in isl])
    if not isl:
        break
    for (x0, y0, x1, y1) in isl:
        keepout_rect(x0 - 0.3, y0 - 0.3, x1 + 0.3, y1 + 0.3, 'no-pour pocket (v4.4 B.Cu stubs)')
b.Save(BRD)
print('saved; removed', len(removed))
