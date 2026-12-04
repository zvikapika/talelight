"""soundapp v4.4 calculations: mute RC, GPIO27 / Q1 drive, rail switching, protection, gain/headroom.
All inputs are stated inline with their source."""
import math

out = []
def p(s=''):
    out.append(s); print(s)

# ---------------------------------------------------------------- 1. Q1 base drive
p('== 1. GPIO27 / Q1 base drive (R1 4.7K, R23 100K) ==')
VDD = 3.3
VBE = 0.70           # BC847B VBE(on) ~0.7 V at the uA-mA base currents here
for rpin in (25, 33, 45):                       # ESP32 output resistance, same bracket as the v4.3 review
    # GPIO27 drives R1 into the base; R23 bleeds 0.7/100k
    ib_total = (VDD - VBE) / (4700 + rpin)
    v_pin = VDD - ib_total * rpin
    ib = ib_total - VBE / 100e3
    p(f'  pin R {rpin:2d} ohm: GPIO27 sources {ib_total*1e3:.3f} mA, pin = {v_pin:.3f} V, Ib = {ib*1e3:.3f} mA')
for vbat in (3.0, 4.2):
    ic = (vbat - 0.1) / 10e3                    # R2 10K collector pull-up to VBAT (gate node of Q2/Q3)
    p(f'  VBAT {vbat}: Ic = {ic*1e3:.3f} mA -> Ib needed at hFE(min) 200 = {ic/200*1e6:.1f} uA; overdrive x{0.546e-3/(ic/200):.0f}')
p(f'  turn-on threshold at GPIO27: VBE*(1+R1/R23) = {VBE*(1+4.7/100):.2f} V')
p('  v4.3 (R1 100R): ~17.6-20.4 mA from GPIO27, pin 2.5-2.8 V (review timing_out.txt); v4.4 saves ~17-20 mA while the rail is on')
v_pin = VDD - (VDD - VBE) / 4733 * 33
p(f'  D1 bias with rail on: cathode side (GPIO27 via R22) {v_pin:.2f} V vs MUTE_N end 3.00 V -> reverse {v_pin-3.0:.2f} V (v4.3: ~0 V, D1 near conduction)')

# ---------------------------------------------------------------- 2. mute RC (unchanged values)
p()
p('== 2. MUTE_N on-timing (R19 100K from VCC_SW, R20 1M, C15 1uF; unchanged in v4.4) ==')
def rc(R19=100e3, R20=1e6, C=1e-6, vsrc=3.3, rpu=None, vpu=4.2):
    # Thevenin of R19 (from VCC_SW), R20 (to GND), optional SHDN pull-up to VDD_AMP
    g = 1 / R19 + 1 / R20 + (1 / rpu if rpu else 0)
    vth = (vsrc / R19 + ((vpu / rpu) if rpu else 0)) / g
    vend = min(vth, vsrc + 0.15)                 # D2 clamps at VCC_SW + Vf
    tau = C / g
    def t(v):
        return -tau * math.log(1 - v / vth) if v < vth else float('inf')
    return tau, vend, t
cases = [('nominal', 1, 1), ('slow (R+1%, C+10%)', 1.01, 1.10), ('fast (R-1%, C-20%)', 0.99, 0.80)]
rows = []
for name, kr, kc in cases:
    for pu in (None, 300e3):
        tau, vend, t = rc(100e3 * kr, 1e6 * kr, 1e-6 * kc, rpu=pu)
        r = (name, 'no SHDN pull-up' if pu is None else 'SHDN pull-up 300k->4.2V', tau * 1e3, vend, t(1.5) * 1e3, t(0.7 * 3.3) * 1e3, t(0.7 * 3.1) * 1e3)
        rows.append(r)
        p('  %-22s %-24s tau %5.1f ms end %.2f V  SHDN>1.5V %5.1f ms  XSMT>0.7*3.3V %5.1f ms  XSMT>0.7*3.1V %5.1f ms' % r)
shdn = [r[4] for r in rows]; xs = [r[5] for r in rows] + [r[6] for r in rows]
p(f'  bracket: SHDN release {min(shdn):.0f}-{max(shdn):.0f} ms, XSMT release {min(xs):.0f}-{max(xs):.0f} ms after the rail is fully on')
RAMP = 150; SIL = 151
p(f'  TaleLight 3.7.44+: soft start {RAMP} ms (PWM LOW phases keep MUTE_N at 0), I2S silence at ~{SIL} ms after rail-on start ->')
p(f'     SHDN release {RAMP+min(shdn):.0f}-{RAMP+max(shdn):.0f} ms, XSMT {RAMP+min(xs):.0f}-{RAMP+max(xs):.0f} ms after rail-on start: '
  f'>= {RAMP+min(shdn)-SIL:.0f} ms after silence starts  OK')
p(f'  TalkieClockie (hard switch, audio at ANNOUNCEMENT_START_DELAY_MS = 200 ms): XSMT <= {max(xs):.0f} ms -> {200-max(xs):.0f} ms margin  OK')
p('  MUTE_N end level: 3.00 V (R19/R20 divider of VCC_SW 3.3 V); v4.3 measured-estimate 2.6-2.9 V because D1 conducted into the drooping GPIO27')
p(f'  XSMT high margin: 3.00 - 2.31 = 0.69 V (v4.3: >= 0.3 V)')
p('  Off path (GPIO27 driven LOW, D1 + R22 100R): unchanged: MUTE_N < 0.4 V within ~0.42 ms (v4.3 review timing_out.txt).')

# ---------------------------------------------------------------- 3. rail switching
p()
p('== 3. Rail switching speed (Q1 BC847B -> Q2/Q3 AO3401A gates, R2 10K) ==')
ciss = 645e-12; qg10 = 14e-9                     # AO3401A: Ciss 645 pF, Qg 14 nC @ 10 V (JLC C15127 data)
qg42 = qg10 * 4.2 / 10                           # scale to a 4.2 V gate swing (first-order)
p(f'  gate load: 2 x AO3401A, Ciss 2 x 645 pF, Qg ~2 x {qg42*1e9:.1f} nC at 4.2 V')
ic_max = min(0.546e-3 * 200, 0.1)
p(f'  turn-on: Q1 can sink hFE*Ib >= 200 x 0.546 mA = {0.546e-3*200*1e3:.0f} mA (BC847 Ic max 100 mA) -> gate discharge ~{2*qg42/ic_max*1e6:.2f} us (v4.3: also Ic-limited, ~0.1 us)')
p(f'  turn-off: R2 10K pulls the gates to VBAT: tau = 10K x 1.29 nF = {10e3*2*ciss*1e6:.1f} us, ~{2*qg42/(4.2/10e3)*1e6:.0f} us through the Miller plateau; unchanged from v4.3')
p('  Q1 storage time: base drive 0.55 mA instead of ~19 mA (Ic 0.41 mA either way) -> ~35x less stored base charge, so Q1 releases faster than on v4.3; '
  'R23 + R1 sink it when GPIO27 goes low. The 20 kHz soft-start PWM (50 us period) is unaffected.')

# ---------------------------------------------------------------- 4. protection
p()
p('== 4. Cell protection: DW01A (PUOLOP datasheet Rev B) + FS8205A (Tech Public datasheet) ==')
rds = {4.5: (19.5e-3, 25e-3), 2.5: (25e-3, 31.5e-3)}
def rds_at(vgs, i):
    (a1, b1), (a2, b2) = rds[2.5], rds[4.5]
    f = (vgs - 2.5) / 2.0
    f = max(0, min(1, f))
    return (a1 + (a2 - a1) * f, b1 + (b2 - b1) * f)[i]
cu = 0.49e-3 * (18.1 / 1.0 + 4.15 / 0.8 + 5.0 / 0.8)    # 35 um copper, 0.49 mOhm/sq: B.Cu 18.1 mm x 1.0, F.Cu 4.15 mm x 0.8, GND 5 mm x 0.8
p(f'  added copper (B- route): ~{cu*1e3:.0f} mOhm')
for vb in (4.2, 3.6, 3.0):
    typ, mx = 2 * rds_at(vb, 0), 2 * rds_at(vb, 1)
    q4 = 0.023 if vb >= 4.0 else (0.027 if vb >= 3.3 else 0.030)
    p(f'  cell {vb} V (gate drive = cell): FS8205A 2 x Rds = {typ*1e3:.0f}-{mx*1e3:.0f} mOhm; added total {(typ+cu)*1e3:.0f}-{(mx+cu)*1e3:.0f} mOhm; '
      f'drop at 1 A: {(typ+cu):.3f}-{(mx+cu):.3f} V (+ Q4 {q4:.3f} V as v4.3) -> cell-to-VBAT {(typ+cu+q4):.3f}-{(mx+cu+q4):.3f} V; '
      f'OC trip (130-170 mV) {0.130/mx:.1f}-{0.170/typ:.1f} A after 7 ms typ (20 max); short (0.82-1.75 V) >= {0.82/mx:.0f} A after 400 us typ')
p('  thresholds vs the 18650 + firmware: overcharge 4.25-4.35 V (TP4054 on the D32 stops at 4.2 V); over-discharge 2.40-2.60 V (release 2.80-3.00 V)')
p('     -> only a backstop below both firmwares\' BATTERY_CRITICAL_MV = 3000 (sleep) ; 0 V-cell charge allowed from 1.2 V charger voltage')
p('  rail-on inrush: v4.3 estimate ~15 A for ~0.1 ms (review); the extra ~60 mOhm lowers it; even 15 A x 50 mOhm = 0.75 V < 0.82 V (min short threshold)')
p('     and 0.1 ms << 400 us short delay -> no trip expected; TaleLight soft-starts anyway. Bench check (TalkieClockie hard switch).')
p('  sustained-load margin: worst normal load ~1.9 A (LED strip full white ~1 A + amp average ~0.9 A at full volume) vs 2.2 A minimum OC trip at a 3.0 V cell (2.6 A at 4.2 V).')

# ---------------------------------------------------------------- 5. gain / headroom
p()
p('== 5. Amp gain 20.1 -> 12.8 dB and firmware compensation ==')
g_old = 2 * 142 / (18 + 10); g_new = 2 * 142 / (18 + 47)
d_db = 20 * math.log10(g_old / g_new)
p(f'  PAM8403: gain = 2 x RF / (RI_int + R_ext), RF 142K, RI_int 18K: v4.3 {g_old:.2f}x = {20*math.log10(g_old):.1f} dB; v4.4 {g_new:.2f}x = {20*math.log10(g_new):.1f} dB; difference {d_db:.2f} dB')
k = 10 ** (d_db / 20)
p(f'  firmware compensation factor = 10^({d_db:.2f}/20) = x{k:.3f}')
p(f'  input HPF: v4.3 1/(2pi x 28K x 100n) = {1/(2*math.pi*28e3*100e-9):.0f} Hz; v4.4 1/(2pi x 65K x 47n) = {1/(2*math.pi*65e3*47e-9):.0f} Hz (100n would give {1/(2*math.pi*65e3*100e-9):.0f} Hz)')
FS = 2.1 * math.sqrt(2)                         # PCM5102A full scale 2.1 Vrms
p(f'  PCM5102A full scale 2.1 Vrms = {FS:.2f} Vpk')
for vdd in (4.2, 3.6, 3.0):
    vclip = 0.894 * vdd                           # BTL peak at 1 % THD: 2.5 W / 4 ohm @ 5 V = 4.47 Vpk = 0.894 x VDD (Diodes DS36439)
    lo = 20 * math.log10(vclip / g_old / FS); hi = 20 * math.log10(vclip / g_new / FS)
    p(f'  VDD {vdd} V: BTL clip ~{vclip:.2f} Vpk ({vclip**2/2/4:.2f} W into 4 ohm, {vclip**2/2/8:.2f} W into 8 ohm); amp clips above {lo:.1f} dBFS (v4.3) / {hi:.1f} dBFS (v4.4)')
for name, mg in (('TaleLight AUDIO_MAX_GAIN', 0.1066), ('TalkieClockie AUDIO_MAX_GAIN', 0.1333)):
    pk_old = FS * mg * g_old
    p(f'  {name} {mg}: 100 % volume = {20*math.log10(mg):.1f} dBFS peak; amp out v4.3 {pk_old:.2f} Vpk; v4.4 without FW change {FS*mg*g_new:.2f} Vpk ({-d_db:.1f} dB); '
      f'v4.4 with x{k:.3f} -> ceiling {mg*k:.4f} ({20*math.log10(mg*k):.1f} dBFS, no digital clipping) -> {FS*mg*k*g_new:.2f} Vpk = same as v4.3')
p('  -> maximum loudness unchanged (the amp clips at the same output voltage, set by VDD); the noise generated after the DAC (DAC analog floor, line run, amp input noise) is amplified 7.3 dB less.')

open('out/calc_out.txt', 'w').write('\n'.join(out) + '\n')
