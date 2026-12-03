import csv,re,collections
from pathlib import Path
p=Path('.local/t165');w=(p/'census-window.txt').read_text().splitlines();offset=float(re.search(r'offset=([\d.]+)',(p/'clock-during.txt').read_text()).group(1));lo=float(w[2].split()[0])-offset;hi=float(w[3].split()[0])-offset
with (p/'census-frames.csv').open() as f:rows=[r for r in csv.DictReader(f) if lo<=int(r['monotonic_ns'])/1e9<=hi and int(r['present_result'])==0]
first,last=int(rows[0]['frame']),int(rows[-1]['frame']);print('frames',first,last,'n',len(rows))
s=(p/'census-engine.log').read_text(errors='replace');s=s[s.rfind('NVN early flush ns='):];assert 'NVN TEX_REVISIT enabled=1' in s
fr=0;blocks=[]
for line in s.splitlines():
 m=re.search(r'\[snk-present\] fr=(\d+)',line)
 if m:fr=int(m.group(1))
 m=re.search(r'NVN TEX_REVISIT d1=(\d+) d2=(\d+) d3=(\d+) d4=(\d+) miss=(\d+) overflow=(\d+) changed=(\d+) slots=(\d+)',line)
 if m and first+120<=fr<=last-60:
  v=list(map(int,m.groups()));assert sum(v[:6])==v[6];blocks.append((fr,v))
assert blocks
sums=[sum(b[1][i] for b in blocks) for i in range(7)];n=60*len(blocks)
print('blocks',len(blocks),'range',blocks[0][0],blocks[-1][0]);print('names d1 d2 d3 d4 miss overflow changed');print('totals',sums);print('per_frame',[round(x/n,2) for x in sums]);print('hit among tracked',round(100*sum(sums[:4])/(sum(sums[:5]) or 1),2),'%');print('overflow proportion',round(100*sums[5]/(sums[6] or 1),2),'%','slots',sorted(set(v[-1] for _,v in blocks)))
