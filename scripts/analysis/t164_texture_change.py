import csv,re,collections
from pathlib import Path
p=Path('.local/t164'); w=(p/'census-window.txt').read_text().splitlines();offset=float(re.search(r'offset=([\d.]+)',(p/'clock-during.txt').read_text()).group(1));lo=float(w[2].split()[0])-offset;hi=float(w[3].split()[0])-offset
with (p/'census-frames.csv').open() as f:rows=[r for r in csv.DictReader(f) if lo<=int(r['monotonic_ns'])/1e9<=hi and int(r['present_result'])==0]
first,last=int(rows[0]['frame']),int(rows[-1]['frame']);print('frames',first,last,'n',len(rows))
s=(p/'census-engine.log').read_text(errors='replace');s=s[s.rfind('NVN early flush ns='):];assert 'NVN TEX_CHANGE enabled=1' in s
fr=0;blocks=[];masks=collections.Counter()
for line in s.splitlines():
 m=re.search(r'\[snk-present\] fr=(\d+)',line)
 if m:fr=int(m.group(1))
 m=re.search(r'NVN TEX_CHANGE mask=(\d+) count=(\d+)',line)
 if m:masks[int(m.group(1))]+=int(m.group(2))
 m=re.search(r'NVN TEX_CHANGE first=(\d+) equal=(\d+)',line)
 if m:
  if first+120<=fr<=last-60:blocks.append((fr,masks,int(m.group(1)),int(m.group(2))))
  masks=collections.Counter()
assert blocks
c=collections.Counter()
for _,m,_,_ in blocks:c.update(m)
n=60*len(blocks)
print('blocks',len(blocks),'frame range',blocks[0][0],blocks[-1][0]);print('per frame first/equal/changed',round(sum(x[2] for x in blocks)/n,2),round(sum(x[3] for x in blocks)/n,2),round(sum(c.values())/n,2));print('masks',[(hex(k),v,round(v/n,2)) for k,v in c.most_common()]);print('flags',[(name,round(sum(v for m,v in c.items() if m&bit)/n,2)) for name,bit in [('serial',1),('memory',2),('swizzle/stencil',4),('descriptor',8),('layout',16),('view',32)]]); print('zero',c[0])
