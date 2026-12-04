import csv, sys, collections
d = sys.argv[1]
bom = list(csv.DictReader(open(d + '/bom.csv', encoding='utf-8-sig')))
pos = list(csv.DictReader(open(d + '/positions.csv', encoding='utf-8-sig')))
brefs = []
for r in bom:
    brefs += [x.strip() for x in r['Designator'].split(',')]
prefs = [r['Designator'] for r in pos]
print('BOM lines', len(bom), 'BOM refs', len(brefs), 'CPL refs', len(prefs))
print('in BOM not CPL', sorted(set(brefs) - set(prefs)), 'in CPL not BOM', sorted(set(prefs) - set(brefs)))
lc = collections.Counter(r['LCSC Part #'] for r in bom)
print('missing LCSC', [r['Designator'] for r in bom if not r['LCSC Part #'].strip()])
print('repeated LCSC across lines', [k for k, v in lc.items() if v > 1])
vf = collections.Counter((r['Value'], r['Footprint']) for r in bom)
print('repeated Value+Footprint across lines', [k for k, v in vf.items() if v > 1])
print('LCSC list:', ' '.join(sorted(lc)))
