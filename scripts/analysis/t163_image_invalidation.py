import csv,re,statistics
from pathlib import Path
p=Path('.local/t163'); w=(p/'census-window.txt').read_text().splitlines();offset=float(re.search(r'offset=([\d.]+)',(p/'clock-during.txt').read_text()).group(1)); lo=float(w[2].split()[0])-offset;hi=float(w[3].split()[0])-offset
with (p/'census-frames.csv').open() as f: rows=[r for r in csv.DictReader(f) if lo<=int(r['monotonic_ns'])/1e9<=hi and int(r['present_result'])==0]
first,last=int(rows[0]['frame']),int(rows[-1]['frame']);print('window',lo,hi,'frames',first,last,'n',len(rows))
s=(p/'census-engine.log').read_text(errors='replace');s=s[s.rfind('NVN early flush ns='):];assert 'NVN IMG_CENSUS enabled=1' in s
fr=0;blocks=[]
for line in s.splitlines():
 m=re.search(r'\[snk-present\] fr=(\d+)',line)
 if m:fr=int(m.group(1))
 m=re.search(r'NVN IMG_CENSUS front=(\d+) epoch=(\d+) collision=(\d+) invalid=(\d+) map_valid=(\d+) map_missing=(\d+) map_invalid=(\d+) collision_recovered=(\d+) front_revision=(\d+) front_image=(\d+) map_revision=(\d+) map_image=(\d+)',line)
 if m and first+120<=fr<=last-60:
  v=list(map(int,m.groups()));assert sum(v[1:4])==sum(v[4:7]);assert v[7]<=v[2] and v[7]<=v[4];assert v[8]+v[9]==v[3] and v[10]+v[11]==v[6];blocks.append((fr,v))
assert blocks
sums=[sum(b[1][i] for b in blocks) for i in range(12)]
print('blocks',len(blocks),'frame range',blocks[0][0],blocks[-1][0]); print('names front epoch collision invalid map_valid map_missing map_invalid collision_recovered front_revision front_image map_revision map_image');print('totals',sums);print('per_frame',[round(x/(len(blocks)*60),2) for x in sums]);print('collision recovery proportion', round(100*sums[7]/sum(sums[:4]),2),'% of front lookups')
