import json, sys, re, collections
def norm(s):
    return re.sub(r'\[[^\]]*\]', '[]', s)
def items(path):
    d = json.load(open(path))
    out = []
    for key in ('violations', 'unconnected_items', 'schematic_parity'):
        for v in d.get(key, []):
            desc = ' | '.join(sorted(norm(i.get('description', '')) for i in v.get('items', [])))
            out.append((key, v.get('type'), v.get('severity'), desc))
    for sh in d.get('sheets', []):
        for v in sh.get('violations', []):
            desc = ' | '.join(sorted(norm(i.get('description', '')) for i in v.get('items', [])))
            out.append(('erc', v.get('type'), v.get('severity'), desc))
    return out
a = collections.Counter(items(sys.argv[1])); b = collections.Counter(items(sys.argv[2]))
print('base', sum(a.values()), 'new', sum(b.values()))
sev = collections.Counter((k[0], k[2]) for k in b.elements()); print('new by sev', dict(sev))
print('--- added in new:')
for k, n in (b - a).items(): print(n, k)
print('--- gone from base:')
for k, n in (a - b).items(): print(n, k)
