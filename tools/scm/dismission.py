import os, sys, struct, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scmdis
d = scmdis.d
base = 0x6498 - 8
n = struct.unpack_from('<I', d, base - 4)[0]
offs = list(struct.unpack_from('<%dI' % n, d, base))
mi = int(sys.argv[1])
a, b = offs[mi], (offs[mi + 1] if mi + 1 < n else len(d))
out = []
pc = a
bad = 0
while pc < b and bad < 40:
    end = scmdis.dis(pc, b, out=out.append)
    if end < b:
        bad += 1
        out.append('---- desync at %x' % end)
        pc = end + 1
    else:
        break
res = []
for l in out:
    l = re.sub(r'(GOTO|GOTO_IF_FALSE|GOSUB_ARGS|op050) (-\d+)', lambda m: '%s %s(->%06x)' % (m.group(1), m.group(2), a - int(m.group(2))), l)
    res.append(l)
open(os.path.join(scmdis.D, 'm%d.txt' % mi), 'w').write('\n'.join(res))
print('mission', mi, hex(a), hex(b), 'lines', len(res), 'bad', bad)
