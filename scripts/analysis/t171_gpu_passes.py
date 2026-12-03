import re,statistics,collections
from pathlib import Path
s=Path('.local/t171/gpass-engine.log').read_text(errors='replace');start=s.rfind('PASS-LIVE armed: 8 frames');assert start>=0;s=s[start:]
bounds={};summaries=collections.defaultdict(list);passes=collections.defaultdict(list)
for line in s.splitlines():
 m=re.search(r'NVN GPASS boundary frame=(\d+) slots=(\d+) skipped_slots=(\d+) reserved_queries=(\d+)',line)
 if m:bounds[int(m[1])]=tuple(map(int,m.groups()[1:]));continue
 m=re.search(r'NVN GPASS frame=(\d+) slot=(\d+) ring=\d+ summary recorded=(\d+) complete=(\d+) skipped=(\d+) queries=(\d+) result=(-?\d+) pass_us=([\d.]+) compute_us=([\d.]+) span_us=([-\d.]+)',line)
 if m:summaries[int(m[1])].append(tuple(map(float,m.groups()[2:])));continue
 m=re.search(r'NVN GPASS frame=(\d+) slot=\d+ ring=\d+ i=\d+ kind=pass us=([\d.]+) (\d+x\d+) att=(\d+) fmt=(\d+) draws=(\d+) verts=(\d+) first=(\S+) last=(\S+) mixed=(\d+) dz=(\d+) used=(\S+)',line)
 if m:
  fr=int(m[1]);passes[fr].append((float(m[2]),m[3],int(m[4]),int(m[6]),m[8],int(m[10]),m[12]))
frames=sorted(bounds);print('frames',frames);assert len(frames)==8
for f in frames:
 slots,skipped,queries=bounds[f];a=summaries[f];assert len(a)==slots,(f,slots,len(a));assert not skipped and all(x[0]==x[1] and x[2]==0 and x[4]==0 for x in a),(f,a)
 geom=[x for x in passes[f] if x[2]==5 and x[1]=='1600x900'];light=[x for x in passes[f] if '183334461b277951' in x[4] and x[5]==0]
 print(f,'slots',slots,'pass_us',sum(x[5] for x in a),'compute_us',sum(x[6] for x in a),'geom max',max(geom,default=None),'lighting',light)
agg=collections.defaultdict(list)
for f in frames:
 for us,size,att,draws,first,mixed,used in passes[f]:
  if draws==1 and not mixed:agg[(first,size,att,used)].append(us)
print('largest recurring single draw')
for k,v in sorted(agg.items(),key=lambda p:-statistics.median(p[1]))[:12]:print('n',len(v),'median_us',statistics.median(v),'key',k)
