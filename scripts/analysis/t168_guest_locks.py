from pathlib import Path
import re,collections
p=Path('.local/t168');w=(p/'profile-window.txt').read_text().splitlines();off=float(re.search(r'offset=([\d.]+)',(p/'clock-during.txt').read_text()).group(1));lo=float(w[2].split()[0])-off;hi=float(w[3].split()[0])-off
cats=collections.Counter();pairs=collections.Counter();total=0
for b in (p/'samples.txt').read_text().split('\nsample:\n')[1:]:
 def f(k):
  m=re.search(r'^  '+k+r': (.*)$',b,re.M);return m.group(1) if m else ''
 if not lo<=int(f('time'))/1e9<=hi or f('thread_name')!='ffrs-guest':continue
 total+=1;sym=f('symbol');chain=re.findall(r'^    symbol: (.*)$',b,re.M)
 if any(z in sym for z in ('pthread_mutex','__aarch64_cas','__futex')):
  visible=next((x for x in chain if not any(z in x for z in ('pthread_mutex','__aarch64_cas','__futex'))),'unresolved')
  cats[visible]+=1;pairs[(sym,visible)]+=1
print('ffrs guest total',total,'lock leaf samples',sum(cats.values()))
for k,v in cats.most_common(15):print(v,k[:200])
print('leaf and caller')
for (a,b),v in pairs.most_common(15):print(v,a[:50],b[:130])
