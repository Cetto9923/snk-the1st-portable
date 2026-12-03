import csv,re,statistics,math
from pathlib import Path
from perfetto.trace_processor import TraceProcessor
p=Path('.local/t170');w=(p/'profile-window.txt').read_text().splitlines();pid=int(w[1]);off=float(re.search(r'offset=([\d.]+)',(p/'clock-during.txt').read_text()).group(1));lo0=int((float(w[2].split()[0])-off)*1e9);hi0=int((float(w[3].split()[0])-off)*1e9)
def q(t,sql):return [r.__dict__ for r in t.query(sql)]
def pct(a,z):return sorted(a)[math.ceil(len(a)*z)-1]
with TraceProcessor(trace=str(p/'route.trace')) as t:
 errors=q(t,"SELECT name,value FROM stats WHERE value AND severity IN ('error','data_loss')")
 clocks=q(t,"SELECT ts-clock_value AS delta FROM clock_snapshot WHERE clock_name='MONOTONIC'")
 print('errors',errors);print('clock',clocks)
 assert not errors and clocks
 shifts=[r['delta'] for r in clocks];assert max(shifts)-min(shifts)<1000
 delta=int(statistics.median(shifts));lo,hi=lo0+delta,hi0+delta;bounds=q(t,'SELECT * FROM trace_bounds')[0];assert bounds['start_ts']<lo<hi<bounds['end_ts']
 proc=q(t,f"SELECT upid,pid,name FROM process WHERE pid={pid} AND name='org.snk.the1st.t118memo'");assert len(proc)==1,proc;upid=proc[0]['upid']
 threads=q(t,f"SELECT th.utid,th.tid,th.name,sum(min(s.ts+s.dur,{hi})-max(s.ts,{lo})) ns FROM sched s JOIN thread th ON s.utid=th.utid WHERE th.upid={upid} AND s.dur>0 AND s.ts<{hi} AND s.ts+s.dur>{lo} GROUP BY th.utid ORDER BY ns DESC LIMIT 10")
 print('window seconds',(hi-lo)/1e9,'top game threads',threads)
 with (p/'profile-frames.csv').open() as f:frames=[r for r in csv.DictReader(f) if lo0<=int(r['monotonic_ns'])<=hi0 and r['present_result']=='0']
 print('frames',len(frames),'first last',frames[0]['frame'],frames[-1]['frame'])
 for th in threads[:4]:
  utid=th['utid'];common=f'utid={utid} AND dur>0 AND ts<{hi} AND ts+dur>{lo}'
  states=q(t,f'SELECT state,sum(min(ts+dur,{hi})-max(ts,{lo})) ns FROM thread_state WHERE {common} GROUP BY state')
  cpus=q(t,f'SELECT cpu,sum(min(ts+dur,{hi})-max(ts,{lo})) ns FROM sched WHERE {common} GROUP BY cpu')
  runs=q(t,f'SELECT ts,dur FROM sched WHERE {common} ORDER BY ts')
  per=[]
  for a,b in zip(frames,frames[1:]):
   x=int(a['monotonic_ns'])+delta;y=int(b['monotonic_ns'])+delta
   per.append(sum(max(0,min(y,z['ts']+z['dur'])-max(x,z['ts'])) for z in runs if z['ts']<y and z['ts']+z['dur']>x)/1e6)
  print('thread',th['tid'],th['name'],'states ms',[(z['state'],round(z['ns']/1e6,2)) for z in states],'cpus ms',[(z['cpu'],round(z['ns']/1e6,2)) for z in cpus],'on cpu per game interval median/p95',round(pct(per,.5),3),round(pct(per,.95),3))
 print('gpu_slice count',q(t,f'SELECT count(*) n FROM gpu_slice WHERE ts BETWEEN {lo} AND {hi}')[0]['n'])
