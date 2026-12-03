from pathlib import Path
from collections import Counter
import re, hashlib
p=Path('.local/t143/samples.txt'); counts=Counter(); leaves=Counter(); total=0
for block in p.read_text().split('\n\n'):
 lines=block.splitlines()
 if len(lines)<2: continue
 m=re.search(r'\s(\d+\.\d+):', lines[0])
 if not m or not 32907.056<=float(m.group(1))<=32928.146: continue
 total+=1
 leaf=lines[1]
 if '::descriptors_build((anonymous namespace)::Descriptors&, (anonymous namespace)::Commands&, bool) (' in leaf:
  n=int(leaf.strip().split()[0],16)-0x6d48cc5000
  counts[n//64*64]+=1; leaves[n]+=1
print('sha256',hashlib.sha256(p.read_bytes()).hexdigest()); print('total',total,'descriptor_self',sum(counts.values()))
print('64-byte code buckets:')
for addr,count in counts.most_common(20): print(hex(addr),count)
print('exact addresses:')
for addr,count in leaves.most_common(20): print(hex(addr),count)
