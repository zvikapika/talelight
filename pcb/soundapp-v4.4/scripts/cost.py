import csv, sys, json, math
sys.path.insert(0, '.')
import jlc
bom = list(csv.DictReader(open(sys.argv[1], encoding='utf-8-sig')))
cache = {}
def info(code):
    if code not in cache:
        r = [c for c in jlc.q(code, None, 3) if c.get('componentCode') == code]
        cache[code] = r[0] if r else None
    return cache[code]
def price_at(c, qty):
    ps = c.get('componentPrices') or []
    p = ps[0]['productPrice'] if ps else 0
    for t in ps:
        if qty >= t['startNumber']:
            p = t['productPrice']
    return p
rows = []
for r in bom:
    refs = [x.strip() for x in r['Designator'].split(',')]
    c = info(r['LCSC Part #'])
    rows.append((r, len(refs), c))
def total(N, mode):
    s = 0
    for r, n, c in rows:
        if c is None: continue
        q = n * N + (c.get('lossNumber') or 0)
        if mode == 'least':
            q = max(q, c.get('leastPatchNumber') or 0)
        q = max(q, c.get('minPurchaseNum') or 1)
        s += q * price_at(c, q)
    return s
for mode in ('loss', 'least'):
    print(mode, 'N=5 %.2f  N=10 %.2f' % (total(5, mode), total(10, mode)))
if len(sys.argv) > 2:
    with open(sys.argv[2], 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow(['refs', 'qty_per_board', 'value', 'footprint', 'lcsc', 'mpn', 'type', 'preferred', 'stock', 'loss', 'least_patch', 'minPurchase', 'price_1', 'unit_at_5', 'unit_at_10'])
        for r, n, c in rows:
            q5 = max(n * 5 + c['lossNumber'], c['minPurchaseNum']); q10 = max(n * 10 + c['lossNumber'], c['minPurchaseNum'])
            w.writerow([r['Designator'], n, r['Value'], r['Footprint'], r['LCSC Part #'], c['componentModelEn'], {'base': 'Basic', 'expand': 'Extended'}.get(c['componentLibraryType'], c['componentLibraryType']),
                        c['preferredComponentFlag'], c['stockCount'], c['lossNumber'], c['leastPatchNumber'], c['minPurchaseNum'],
                        (c.get('componentPrices') or [{}])[0].get('productPrice'), price_at(c, q5), price_at(c, q10)])
    ext = [(r['LCSC Part #'], r['Designator']) for r, n, c in rows if c['componentLibraryType'] == 'expand' and not c['preferredComponentFlag']]
    print('Extended (fee) lines:', len(ext), ext)
    print('min stock:', min((c['stockCount'], r['LCSC Part #']) for r, n, c in rows))
