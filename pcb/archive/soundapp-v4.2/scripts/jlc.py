import json, subprocess, sys
URL = 'https://jlcpcb.com/api/overseas-pcb-order/v1/shoppingCart/smtGood/selectSmtComponentList'
def q(keyword, extra=None, n=10):
    body = {"keyword": keyword, "currentPage": 1, "pageSize": n}
    if extra: body.update(extra)
    r = subprocess.run(['curl', '-s', '-X', 'POST', URL, '-H', 'Content-Type: application/json', '-d', json.dumps(body)], capture_output=True, text=True)
    try:
        d = json.loads(r.stdout)
    except Exception:
        print('ERR', r.stdout[:200]); return []
    lst = (((d.get('data') or {}).get('componentPageInfo') or {}).get('list')) or []
    return lst
if __name__ == '__main__':
    extra = json.loads(sys.argv[2]) if len(sys.argv) > 2 else None
    for c in q(sys.argv[1], extra, int(sys.argv[3]) if len(sys.argv) > 3 else 10):
        prices = c.get('componentPrices') or []
        p1 = prices[0]['productPrice'] if prices else None
        print(c.get('componentCode'), '|', c.get('componentModelEn'), '|', c.get('componentSpecificationEn'), '|', c.get('componentLibraryType'), '| pref', c.get('preferredComponentFlag'), '| stock', c.get('stockCount'), '| $', p1, '|', (c.get('describe') or '')[:110])
