import collections,re
from pathlib import Path
p=Path('.local/t168');w=(p/'profile-window.txt').read_text().splitlines();off=float(re.search(r'offset=([\d.]+)',(p/'clock-during.txt').read_text()).group(1));lo=float(w[2].split()[0])-off;hi=float(w[3].split()[0])-off
counts=collections.Counter();tidcounts=collections.Counter();leaf=collections.defaultdict(collections.Counter);stacks=collections.defaultdict(collections.Counter);n=0
for b in (p/'samples.txt').read_text().split('\nsample:\n')[1:]:
 def f(k):
  m=re.search(r'^  '+re.escape(k)+r': (.*)$',b,re.M);return m.group(1) if m else ''
 t=int(f('time'))/1e9
 if not lo<=t<=hi:continue
 name=f('thread_name');tid=f('thread_id');n+=1;counts[name]+=1;tidcounts[(name,tid)]+=1;leaf[name][f('symbol')]+=1
 syms=re.findall(r'^    symbol: (.*)$',b,re.M)
 if syms:stacks[name][syms[0]]+=1
print('window',lo,hi,'samples',n)
print('thread names')
for name,v in counts.most_common(15):print(name,v,round(100*v/n,2),'%')
print('top thread IDs')
for (name,tid),v in tidcounts.most_common(12):print(name,tid,v,round(100*v/n,2),'%')
for name in ['dm-gfx','ffrs-guest','ParallelUpdate']:
 print('\n',name,'samples',counts[name]);print('leaf');
 for k,v in leaf[name].most_common(12):print(v,k[:180])
 print('immediate caller')
 for k,v in stacks[name].most_common(8):print(v,k[:180])
