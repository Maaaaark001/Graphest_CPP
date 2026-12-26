import json, sys, collections, io
sys.stdout=io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
res={c['id']:c for c in json.load(open(sys.argv[1]))}
cases=json.load(open('tests/data/upstream_cases.json', encoding='utf-8'))
cs=cases['cases'] if isinstance(cases,dict) else cases
rows=[]
for c in cs:
    r=res.get(c['id'])
    if not r: continue
    rows.append((r.get('match',0), r.get('bad',0), r.get('status'), c.get('file','?'), c.get('expr','?')))
ok=[x for x in rows if x[2]=='ok']
print('total',len(rows),'ok',len(ok),'exact',sum(1 for x in ok if x[0]==1.0))
fails=[x for x in rows if x[2]!='ok']
print('failed',len(fails))
for f in fails[:15]: print('FAIL',f[2],f[3],f[4][:60])
ok.sort()
for x in ok[:35]: print(f'{x[0]*100:8.3f}% bad={x[1]:7d} {x[3]:13s} {x[4][:46]!r}')
