import re, uuid, os, sys
P = 'repo/soundapp/v4.4/soundapp-v4.4.kicad_sch'
LIBS = os.path.expanduser('~/Applications/KiCad/KiCad.app/Contents/SharedSupport/symbols')
ROOT = '/78bfaea8-6385-422a-a4cd-f9d814cf81c8'
PROJ = 'soundapp-v4.4'
t = open(P).read()
U = lambda: str(uuid.uuid4())

def top_blocks(text):
    """yield (start, end) of top-level '\t(xxx' blocks"""
    i = 0
    out = []
    for m in re.finditer(r'\n\t\((\w+)', text):
        out.append((m.start() + 1, m.group(1)))
    return out

def block_at(text, start):
    # start index of '\t(' ; find matching paren
    i = text.index('(', start)
    depth = 0
    j = i
    while True:
        c = text[j]
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
            if depth == 0:
                return i, j + 1
        elif c == '"':
            j += 1
            while text[j] != '"':
                if text[j] == '\\':
                    j += 1
                j += 1
        j += 1

def find_symbol(text, ref):
    for m in re.finditer(r'\n\t\(symbol\n', text):
        s, e = block_at(text, m.start() + 1)
        blk = text[s:e]
        if re.search(r'\(property "Reference" "%s"' % re.escape(ref), blk):
            return s, e
    raise KeyError(ref)

def set_prop(blk, name, val):
    new, n = re.subn(r'(\(property "%s" )"[^"]*"' % re.escape(name), lambda m: m.group(1) + '"%s"' % val, blk, count=1)
    assert n == 1, (name, blk[:80])
    return new

def set_flag(blk, flag, val):
    new, n = re.subn(r'\(%s (yes|no)\)' % flag, '(%s %s)' % (flag, val), blk, count=1)
    assert n == 1, flag
    return new

def edit_symbol(ref, props=None, flags=None, extra_prop=None):
    global t
    s, e = find_symbol(t, ref)
    blk = t[s:e]
    for k, v in (props or {}).items():
        blk = set_prop(blk, k, v)
    for k, v in (flags or {}).items():
        blk = set_flag(blk, k, v)
    if extra_prop:
        # add LCSC Part # after Description property
        m = re.search(r'\(property "Description" "[^"]*"', blk)
        ps, pe = block_at(blk, m.start())
        at = re.search(r'\(at ([-\d. ]+)\)', blk).group(1)
        x, y = at.split()[:2]
        add = '\n\t\t(property "%s" "%s"\n\t\t\t(at %s %s 0)\n\t\t\t(hide yes)\n\t\t\t(show_name no)\n\t\t\t(do_not_autoplace no)\n\t\t\t(effects\n\t\t\t\t(font\n\t\t\t\t\t(size 1.27 1.27)\n\t\t\t\t)\n\t\t\t)\n\t\t)' % (extra_prop[0], extra_prop[1], x, y)
        blk = blk[:pe] + add + blk[pe:]
    t = t[:s] + blk + t[e:]

# ---------------------------------------------------------------- value changes
edit_symbol('R1', {'Value': '4.7K', 'LCSC Part #': 'C17673'})
edit_symbol('R17', {'Value': '47K', 'LCSC Part #': 'C17713'})
edit_symbol('R18', {'Value': '47K', 'LCSC Part #': 'C17713'})
edit_symbol('C13', {'Value': '47nF', 'LCSC Part #': 'C53134'})
edit_symbol('C14', {'Value': '47nF', 'LCSC Part #': 'C1622'})
JPDESC = {'JP1': 'SW34 UP: 10K pull-up on GPIO34 (DNP; bottom side, hand-fit 0805 0R or solder bridge)', 'JP2': 'SW34 DN: 10K pull-down on GPIO34 (DNP)',
          'JP3': 'BTN39 UP: 10K pull-up on GPIO39 (fitted)', 'JP4': 'BTN39 DN: 10K pull-down on GPIO39 (DNP)'}
for jp in ('JP1', 'JP2', 'JP3', 'JP4'):
    edit_symbol(jp, {'Value': '0R', 'Footprint': 'soundapp:R_0805_2012Metric_NoPaste' if jp == 'JP1' else 'Resistor_SMD:R_0805_2012Metric', 'Description': JPDESC[jp]},
                {'in_bom': 'yes', 'in_pos_files': 'yes', 'dnp': 'no' if jp == 'JP3' else 'yes'},
                extra_prop=('LCSC Part #', 'C17477'))

# ---------------------------------------------------------------- J2 pin1: GND symbol -> BAT_N label
for m in re.finditer(r'\n\t\(symbol\n\t\t\(lib_id "power:GND"\)\n\t\t\(at 151.13 91.44 270\)', t):
    s, e = block_at(t, m.start() + 1)
    t = t[:s] + '__J2GND__' + t[e:]
    break
else:
    raise SystemExit('J2 GND not found')

# J12 label GPIO15 -> TOUCH_PAD
# split the U1.GPIO15 -> J12 wire for R26 (510R, chip side) : wire 111.76->113.03, R26 113.03..120.65
t, n = re.subn(r'\t\(wire\n\t\t\(pts\n\t\t\t\(xy 111.76 81.28\) \(xy 120.65 81.28\)\n\t\t\)', '\t(wire\n\t\t(pts\n\t\t\t(xy 111.76 81.28) (xy 113.03 81.28)\n\t\t)', t)
assert n == 1

# ---------------------------------------------------------------- lib symbols
def lib_block(libfile, name, newname=None, renum=None):
    tt = open(os.path.join(LIBS, libfile)).read()
    m = re.search(r'\n\t\(symbol "%s"\n' % re.escape(name), tt)
    s, e = block_at(tt, m.start() + 1)
    blk = tt[s:e]
    lib = libfile.replace('.kicad_sym', '')
    full = newname or '%s:%s' % (lib, name)
    blk = blk.replace('(symbol "%s"' % name, '(symbol "%s"' % full, 1)
    if renum:
        blk = renum(blk)
    # indent one more tab
    blk = '\n'.join('\t' + l for l in blk.split('\n'))
    return blk, tt

def fs_renum(blk):
    # unit 1 of Q_Dual_NMOS_S1G1S2G2D2D1: S=1, G=2, D=6  -> FS8205A: S1=1, G1=6, D=2
    u1s = blk.index('_1_1"')
    u2s = blk.index('_2_1"')
    part = blk[u1s:u2s]
    part = part.replace('(number "2"', '(number "TMPG"').replace('(number "6"', '(number "2"').replace('(number "TMPG"', '(number "6"')
    blk = blk[:u1s] + part + blk[u2s:]
    blk = blk.replace('Q_Dual_NMOS_S1G1S2G2D2D1_', 'FS8205A_')
    blk = re.sub(r'\(property "Value" "[^"]*"', '(property "Value" "FS8205A"', blk)
    blk = re.sub(r'\(property "Footprint" "[^"]*"', '(property "Footprint" "Package_TO_SOT_SMD:SOT-23-6"', blk)
    blk = re.sub(r'\(property "Description" "[^"]*"', '(property "Description" "Dual N-MOSFET, common drain, 20 V 6 A (FS8205A, SOT-23-6: 1 S1, 2 D, 3 S2, 4 G2, 5 D, 6 G1)"', blk)
    return blk

new_libs = []
b, _ = lib_block('Battery_Management.kicad_sym', 'DW01A'); new_libs.append(b)
b, _ = lib_block('Device.kicad_sym', 'D_TVS'); new_libs.append(b)
b, _ = lib_block('Connector.kicad_sym', 'TestPoint'); new_libs.append(b)
fsb, _ = lib_block('Transistor_FET.kicad_sym', 'Q_Dual_NMOS_S1G1S2G2D2D1', newname='soundapp:FS8205A', renum=fs_renum)
new_libs.append(fsb)
# project symbol library (so ERC finds soundapp:FS8205A)
proj_lib = '(kicad_symbol_lib\n\t(version 20251024)\n\t(generator "kicad_symbol_editor")\n\t(generator_version "10.0")\n' + \
    '\n'.join(l[1:] if l.startswith('\t') else l for l in fsb.split('\n')).replace('(symbol "soundapp:FS8205A"', '(symbol "FS8205A"', 1) + '\n)\n'
open('repo/soundapp/v4.4/soundapp.kicad_sym', 'w').write(proj_lib)
open('repo/soundapp/v4.4/sym-lib-table', 'w').write('(sym_lib_table\n\t(version 7)\n\t(lib (name "soundapp")(type "KiCad")(uri "${KIPRJMOD}/soundapp.kicad_sym")(options "")(descr "soundapp project symbols (FS8205A)"))\n)\n')
i = t.index('\n\t(lib_symbols\n') + len('\n\t(lib_symbols\n')
t = t[:i] + '\n'.join(new_libs) + '\n' + t[i:]

# ---------------------------------------------------------------- generators
pwr_n = max(int(x) for x in re.findall(r'"#PWR0*(\d+)"', t))
def eff(just=None, hide=False, size=1.27):
    j = '\n\t\t\t\t(justify %s)' % just if just else ''
    return '(effects\n\t\t\t\t(font\n\t\t\t\t\t(size %s %s)\n\t\t\t\t)%s\n\t\t\t)' % (size, size, j)

def prop(name, val, x, y, ang=0, hide=False, just=None):
    h = '\n\t\t\t(hide yes)' if hide else ''
    return '\t\t(property "%s" "%s"\n\t\t\t(at %s %s %s)%s\n\t\t\t(show_name no)\n\t\t\t(do_not_autoplace no)\n\t\t\t%s\n\t\t)' % (name, val, fmt(x), fmt(y), ang, h, eff(just))

def fmt(v):
    return ('%.4f' % v).rstrip('0').rstrip('.')

def symbol(lib_id, ref, val, x, y, rot, fp='', lcsc=None, desc='', pins=('1', '2'), unit=1, in_bom=True, dnp=False, refpos=None, valpos=None, hide_val=False, extra=()):
    rx, ry = refpos or (x + 2.54, y - 1.27)
    vx, vy = valpos or (x + 2.54, y + 1.27)
    ps = [prop('Reference', ref, rx, ry, 0, just='left'),
          prop('Value', val, vx, vy, 0, hide=hide_val, just='left'),
          prop('Footprint', fp, x, y, 0, hide=True),
          prop('Datasheet', '', x, y, 0, hide=True),
          prop('Description', desc, x, y, 0, hide=True)]
    if lcsc:
        ps.append(prop('LCSC Part #', lcsc, x, y, 0, hide=True))
    for k, v in extra:
        ps.append(prop(k, v, x, y, 0, hide=True))
    pin_s = ''.join('\n\t\t(pin "%s"\n\t\t\t(uuid "%s")\n\t\t)' % (p, U()) for p in pins)
    yn = lambda b: 'yes' if b else 'no'
    return ('\t(symbol\n\t\t(lib_id "%s")\n\t\t(at %s %s %s)\n\t\t(unit %d)\n\t\t(body_style 1)\n\t\t(exclude_from_sim no)\n\t\t(in_bom %s)\n\t\t(on_board yes)\n\t\t(in_pos_files %s)\n\t\t(dnp %s)\n\t\t(uuid "%s")\n%s%s\n\t\t(instances\n\t\t\t(project "%s"\n\t\t\t\t(path "%s"\n\t\t\t\t\t(reference "%s")\n\t\t\t\t\t(unit %d)\n\t\t\t\t)\n\t\t\t)\n\t\t)\n\t)\n'
            % (lib_id, fmt(x), fmt(y), rot, unit, yn(in_bom), yn(in_bom), yn(dnp), U(), '\n'.join(ps), pin_s, PROJ, ROOT, ref, unit))

def gnd(x, y, rot=0):
    global pwr_n
    pwr_n += 1
    ref = '#PWR%03d' % pwr_n
    vy = y + 5.08 if rot == 0 else y
    return ('\t(symbol\n\t\t(lib_id "power:GND")\n\t\t(at %s %s %s)\n\t\t(unit 1)\n\t\t(body_style 1)\n\t\t(exclude_from_sim no)\n\t\t(in_bom yes)\n\t\t(on_board yes)\n\t\t(in_pos_files yes)\n\t\t(dnp no)\n\t\t(uuid "%s")\n%s\n%s\n%s\n%s\n%s\n\t\t(pin "1"\n\t\t\t(uuid "%s")\n\t\t)\n\t\t(instances\n\t\t\t(project "%s"\n\t\t\t\t(path "%s"\n\t\t\t\t\t(reference "%s")\n\t\t\t\t\t(unit 1)\n\t\t\t\t)\n\t\t\t)\n\t\t)\n\t)\n'
            % (fmt(x), fmt(y), rot, U(), prop('Reference', ref, x, y + 6.35, 0, hide=True), prop('Value', 'GND', x, vy, 0),
               prop('Footprint', '', x, y, 0, hide=True), prop('Datasheet', '', x, y, 0, hide=True),
               prop('Description', 'Power symbol creates a global label with name \\"GND\\" , ground', x, y, 0, hide=True), U(), PROJ, ROOT, ref))

flg_n = max(int(x) for x in re.findall(r'"#FLG0*(\d+)"', t))
def pwrflag(x, y):
    global flg_n
    flg_n += 1
    ref = '#FLG%02d' % flg_n
    return ('\t(symbol\n\t\t(lib_id "power:PWR_FLAG")\n\t\t(at %s %s 0)\n\t\t(unit 1)\n\t\t(body_style 1)\n\t\t(exclude_from_sim no)\n\t\t(in_bom yes)\n\t\t(on_board yes)\n\t\t(in_pos_files yes)\n\t\t(dnp no)\n\t\t(uuid "%s")\n%s\n%s\n%s\n%s\n%s\n\t\t(pin "1"\n\t\t\t(uuid "%s")\n\t\t)\n\t\t(instances\n\t\t\t(project "%s"\n\t\t\t\t(path "%s"\n\t\t\t\t\t(reference "%s")\n\t\t\t\t\t(unit 1)\n\t\t\t\t)\n\t\t\t)\n\t\t)\n\t)\n'
            % (fmt(x), fmt(y), U(), prop('Reference', ref, x, y - 1.905, 0, hide=True), prop('Value', 'PWR_FLAG', x, y - 3.81, 0),
               prop('Footprint', '', x, y, 0, hide=True), prop('Datasheet', '~', x, y, 0, hide=True),
               prop('Description', 'Special symbol for telling ERC where power comes from', x, y, 0, hide=True), U(), PROJ, ROOT, ref))

def label(name, x, y, rot=0):
    just = {0: 'left bottom', 90: 'left bottom', 180: 'right bottom', 270: 'right bottom'}[rot]
    return '\t(label "%s"\n\t\t(at %s %s %s)\n\t\t(effects\n\t\t\t(font\n\t\t\t\t(size 1.27 1.27)\n\t\t\t)\n\t\t\t(justify %s)\n\t\t)\n\t\t(uuid "%s")\n\t)\n' % (name, fmt(x), fmt(y), rot, just, U())

def wire(*pts):
    xy = ' '.join('(xy %s %s)' % (fmt(a), fmt(b)) for a, b in pts)
    return '\t(wire\n\t\t(pts\n\t\t\t%s\n\t\t)\n\t\t(stroke\n\t\t\t(width 0)\n\t\t\t(type default)\n\t\t)\n\t\t(uuid "%s")\n\t)\n' % (xy, U())

def junction(x, y):
    return '\t(junction\n\t\t(at %s %s)\n\t\t(diameter 0)\n\t\t(color 0 0 0 0)\n\t\t(uuid "%s")\n\t)\n' % (fmt(x), fmt(y), U())

def noconn(x, y):
    return '\t(no_connect\n\t\t(at %s %s)\n\t\t(uuid "%s")\n\t)\n' % (fmt(x), fmt(y), U())

def text(s, x, y, size=1.27):
    s = s.replace('"', '\\"').replace('\n', '\\n')
    return '\t(text "%s"\n\t\t(exclude_from_sim no)\n\t\t(at %s %s 0)\n\t\t(effects\n\t\t\t(font\n\t\t\t\t(size %s %s)\n\t\t\t)\n\t\t\t(justify left top)\n\t\t)\n\t\t(uuid "%s")\n\t)\n' % (s, fmt(x), fmt(y), size, size, U())

R0805 = 'Resistor_SMD:R_0805_2012Metric'
C0603 = 'Capacitor_SMD:C_0603_1608Metric'
add = []
# J2 pin1 now BAT_N
t = t.replace('__J2GND__', label('BAT_N', 151.13, 91.44, 180).strip('\n').lstrip('\t'))

# ---------------- improvement 1: Q1 base pull-down
add.append(symbol('Device:R', 'R23', '100K', 213.36, 125.73, 0, R0805, 'C149504', 'Resistor', refpos=(209.55, 124.46), valpos=(209.55, 127.0)))
add.append(wire((213.36, 120.65), (213.36, 121.92)))
add.append(junction(213.36, 120.65))
add.append(gnd(213.36, 129.54))

# ---------------- improvement 2: cell protection DW01A + FS8205A (block at x 140-215, y 175-222)
add.append(symbol('Battery_Management:DW01A', 'U5', 'DW01A', 172.72, 190.5, 0, 'Package_TO_SOT_SMD:SOT-23-6', 'C351410',
                  'Single-cell Li-ion protection IC (OV 4.30 V, UV 2.50 V, OC 150 mV)', pins=('1', '2', '3', '4', '5', '6'),
                  refpos=(167.64, 182.88), valpos=(167.64, 184.15), extra=(('FT Rotation Offset', '90'),)))
add.append(symbol('Device:R', 'R24', '100R', 149.86, 187.96, 90, R0805, 'C17408', 'Resistor', refpos=(147.32, 185.42), valpos=(147.32, 191.77)))
add.append(symbol('Device:C', 'C16', '100nf', 157.48, 191.77, 0, C0603, 'C14663', 'Unpolarized capacitor', refpos=(158.75, 190.5), valpos=(158.75, 193.04)))
add.append(wire((153.67, 187.96), (162.56, 187.96)))
add.append(junction(157.48, 187.96))
add.append(label('VBAT', 146.05, 187.96, 180))
add.append(wire((162.56, 193.04), (162.56, 195.58)))
add.append(wire((162.56, 195.58), (157.48, 195.58)))
add.append(label('BAT_N', 160.02, 195.58, 0))
add.append(pwrflag(157.48, 187.96))
add.append(pwrflag(162.56, 195.58))
add.append(symbol('Device:R', 'R25', '1K', 186.69, 193.04, 90, R0805, 'C17513', 'Resistor', refpos=(184.15, 190.5), valpos=(184.15, 196.85)))
add.append(gnd(190.5, 193.04))
add.append(noconn(182.88, 187.96))
add.append(label('PROT_OD', 170.18, 198.12, 270))
add.append(label('PROT_OC', 175.26, 198.12, 270))
FSD = 'Dual N-MOSFET, common drain, 20 V 6 A (FS8205A)'
add.append(symbol('soundapp:FS8205A', 'Q5', 'FS8205A', 200.66, 190.5, 0, 'Package_TO_SOT_SMD:SOT-23-6', 'C2830320', FSD,
                  pins=('1', '6', '2'), unit=1, refpos=(204.47, 189.23), valpos=(204.47, 191.77)))
add.append(symbol('soundapp:FS8205A', 'Q5', 'FS8205A', 200.66, 210.82, 0, 'Package_TO_SOT_SMD:SOT-23-6', 'C2830320', FSD,
                  pins=('3', '4', '5'), unit=2, refpos=(204.47, 209.55), valpos=(204.47, 212.09)))
add.append(label('BAT_N', 203.2, 195.58, 270))
add.append(label('PROT_OD', 195.58, 190.5, 180))
add.append(label('PROT_D', 203.2, 185.42, 90))
add.append(gnd(203.2, 215.9))
add.append(label('PROT_OC', 195.58, 210.82, 180))
add.append(label('PROT_D', 203.2, 205.74, 90))
add.append(text(
    'Cell protection (v4.4): DW01A U5 + FS8205A Q5 in the cell\'s NEGATIVE lead.\n'
    'J2.1 (cell -) = BAT_N -> Q5 S1 | common drain | S2 -> GND (board ground = P-).\n'
    'Q4 (reverse-polarity P-FET) stays in the + lead: J2.2 -> Q4 -> VBAT.\n'
    'U5 VCC from VBAT via R24 100R + C16 100n (datasheet values; behind Q4, so a\n'
    'reversed cell cannot drive current into U5). R25 1K = VM sense to P-.\n'
    'Trips: overcharge 4.30 V (rel. 4.10), over-discharge 2.50 V (rel. 2.90),\n'
    'over-current 150 mV / (2 x Rds) = 2.2-4.4 A after ~7 ms, short ~1.4 V.\n'
    'Series R added: Q5 2 x 23 mOhm typ (2 x 29 max) + ~10 mOhm copper:\n'
    '~0.06 V at 1 A (Q4 adds 0.03 V, as v4.3).', 140.97, 220.98))

# ---------------- improvement 3: ESD + touch series R (block x 220-310, y 175-225)
add.append(symbol('Device:R', 'R26', '510R', 116.84, 81.28, 90, 'Resistor_SMD:R_0603_1608Metric', 'C23193', 'Resistor', refpos=(115.57, 78.74), valpos=(115.57, 85.09)))
add.append(label('TOUCH_PAD', 120.65, 81.28, 90))
esd_nets = ['TOUCH_PAD', 'SW', 'BTN', 'ENC_A', 'ENC_B', 'I2C_SDA', 'I2C_SCL', 'NEOPIXEL']
for k, net in enumerate(esd_nets):
    x = 228.6 + k * 10.16
    ref = 'D%d' % (3 + k)
    add.append(symbol('Device:D_TVS', ref, 'RCLAMP0521P', x, 198.12, 90, 'Diode_SMD:D_SOD-882', 'C316043',
                      'Bidirectional ESD TVS, 0.4 pF, 5 V (RCLAMP0521P-N, DFN1006-2)', refpos=(x + 1.27, 196.85), valpos=(x + 1.27, 199.39), hide_val=(k != 0)))
    add.append(label(net, x, 194.31, 90))
    add.append(gnd(x, 201.93))
add.append(text(
    'ESD (v4.4): D3-D10 RCLAMP0521P-N (0.4 pF, 5 V bidirectional) at the connectors:\n'
    'J12 touch (TOUCH_PAD), J10.3 SW (GPIO34), J9.3 BTN (GPIO39), J7.3/J8.3 encoder,\n'
    'J11 I2C SDA/SCL, J5.3 LED data. R26 510R = Espressif\'s recommended series\n'
    'resistor at the chip side of the touch line (470R-2K, 510R preferred).\n'
    'Touch: +0.4 pF on a ~10-20 pF pad+trace -> baseline shift ~2-4 %, re-check thresholds.', 220.98, 208.28))

# ---------------- improvement 4: test points (block x 300-410, y 175-235)
tps = [('VBAT', 'VBAT'), ('BAT_N', 'BAT_N'), ('VBAT_SW', 'VBAT_SW'), ('VCC', 'VCC'), ('VCC_SW', 'VCC_SW'), ('GND', None),
       ('MUTE_N', 'MUTE_N'), ('XSMT', 'XSMT'), ('LCK', 'LCK'), ('DIN', 'DIN'), ('BCK', 'BCK'), ('GPIO27', 'POWER_CTRL'),
       ('OUTL+', 'OUTL_P'), ('OUTL-', 'OUTL_N'), ('OUTR-', 'OUTR_N'), ('OUTR+', 'OUTR_P'), ('VDD_AMP', 'VDD_AMP'), ('GND', None)]
for k, (val, net) in enumerate(tps):
    col, row = k % 9, k // 9
    x = 304.8 + col * 10.16
    y = 187.96 + row * 22.86
    fp = 'TestPoint:TestPoint_Pad_D1.0mm' if val in ('VCC_SW',) else 'TestPoint:TestPoint_Pad_D1.5mm'
    add.append(symbol('Connector:TestPoint', 'TP%d' % (k + 1), val, x, y, 0, fp, None, 'test point (bottom side, bare pad)',
                      pins=('1',), in_bom=False, refpos=(x + 1.27, y - 6.35), valpos=(x + 1.27, y - 5.08)))
    if net is None:
        add.append(gnd(x, y))
    else:
        add.append(label(net, x, y, 270))
# name the amp output nets at J3/J4 (were unnamed)
add.append(label('OUTL_P', 271.78, 62.23, 180))
add.append(label('OUTL_N', 271.78, 64.77, 180))
add.append(label('OUTR_N', 271.78, 74.93, 180))
add.append(label('OUTR_P', 271.78, 77.47, 180))
add.append(text(
    'Test points (v4.4): TP1-TP18, bare 1.5 mm pads (TP5 1.0 mm) on the BOTTOM side,\n'
    'labelled on B.Silk; not assembled. Amp outputs: OUTL+/- = J3 pins 1/2, OUTR+/- = J4 pins 2/1.', 299.72, 236.22))

# ---------------- texts: updated notes
t = t.replace('GPIO34/39 pull select (v4.2):\\nbridge ONE jumper per pin with a\\nsolder blob - never UP and DN.\\nUP = 10K to VCC (always-on 3V3)\\nDN = 10K to GND. All open (default)\\n= pin floats. Knob button: BTN39 UP.\\nTTP223 (active-high): SW34 DN/none.\\nMicroswitch to GND: SW34 UP.',
              'GPIO34/39 pull select (v4.4): JP1-JP4 are 0R 0805\\non the TOP side (JLC-placed). Default BOM:\\nJP3 (BTN39 UP) FITTED, JP1/JP2/JP4 DNP.\\nNever fit UP and DN on one pin.\\nUP = 10K to VCC (always-on 3V3), DN = 10K to GND.\\nTaleLight knob button needs BTN39 UP (fitted).\\nTTP223 (TalkieClockie, push-pull): SW34 none/DN.\\nMicroswitch to GND: fit SW34 UP (0R or solder).')
t = t.replace('Gain 20 dB as the module: R17/R18 10K\\n+ internal 18K/142K; C13/C14 100n ->\\nfc = 1/(2pi*28K*100n) = 57 Hz.',
              'v4.4: gain 12.8 dB (was 20.1): R17/R18 47K\\n+ internal 18K/142K -> 2*142/65 = 4.37x;\\nC13/C14 47n -> fc = 1/(2pi*65K*47n) = 52 Hz.\\nFirmware adds +7.3 dB digital on v4.4 boards.')
t = t.replace('NT1 = the one AGND/GND star point, at\\nU4 pin 11; AGND runs on its own trace.',
              'NT1 = the only board-level AGND/GND join,\\nat U4 pin 11 (the DAC module also ties\\nAGND to GND, so the AGND trace parallels GND).')
t = t.replace('  D1 is reverse-biased: no load on GPIO27 (Q1 base drive as v4.2).',
              '  v4.4: R1 4.7K + R23 100K: GPIO27 sources 0.55 mA and stays ~3.3 V, so D1\\n  is reverse-biased ~0.3 V and MUTE_N reaches the full 3.0 V.')
t = t.replace('PCM5102 module: remove the H bridge of its H3L (XSMT) jumper\\n  (leave L open), else XSMT stays high and SHDN delay ~16 ms.',
              'PCM5102 module: H3L (XSMT) jumper unbridged (as shipped). If a module\\n  has H bridged, XSMT stays high (SHDN delay ~16 ms); L bridged = no audio.')
for needle in ('v4.4: gain 12.8 dB', 'GPIO34/39 pull select (v4.4)', 'only board-level AGND', 'R1 4.7K + R23 100K', 'H3L (XSMT) jumper unbridged'):
    assert needle in t, needle

i = t.index("\n\t(sheet_instances")
if os.environ.get("NOADD"): add = []
if os.environ.get("ONLY"): add = add[:int(os.environ["ONLY"])]
t = t[:i + 1] + ''.join(add) + t[i + 1:]
open(P, 'w').write(t)
print('ok, #PWR up to', pwr_n)
