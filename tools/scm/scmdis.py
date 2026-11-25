# Linear disassembler for the Android LCS main.scm (shapes from optable.json).
import json, os, struct, sys
D = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scratch', 'scm', '')
T = {int(k): v for k, v in json.load(open(D + 'optable.json')).items()}
d = open(D + 'main.scm', 'rb').read()[8:]  # script space starts after the 8-byte header
NAMES = {0x1: 'WAIT', 0x2: 'GOTO', 0x4d: 'GOTO_IF_FALSE', 0xdb: 'ANDOR', 0x5ab: 'GET_PAD_STATE',
         0x572: 'DOES_CHAR_EXIST', 0x11d: 'IS_CHAR_DEAD', 0x50: 'GOSUB', 0x51: 'RETURN'}
# Opcodes whose handler calls a CRunningScript::Locate*/InArea* helper: total typed args.
HELPER = {}
for o in range(0xe8, 0xee): HELPER[o] = 6
for o in range(0xfa, 0x100): HELPER[o] = 8
for o in range(0xee, 0xf1): HELPER[o] = 5
for o in range(0x100, 0x103): HELPER[o] = 6
for o in range(0xf1, 0xf7): HELPER[o] = 6
for o in range(0x103, 0x109): HELPER[o] = 8
for o in range(0xf7, 0xfa): HELPER[o] = 5
for o in range(0x109, 0x10c): HELPER[o] = 6
for o in range(0x19c, 0x1a1): HELPER[o] = 6
for o in range(0x1a1, 0x1a6): HELPER[o] = 8
for o in range(0x1a6, 0x1ab): HELPER[o] = 6
for o in range(0x1ab, 0x1b0): HELPER[o] = 8
HELPER.update({0x1b0: 6, 0x1b1: 8, 0x1b2: 6, 0x1b3: 6, 0x1b4: 8, 0x1b5: 8})
for o in range(0x201, 0x204): HELPER[o] = 5
for o in range(0x204, 0x207): HELPER[o] = 6
for o in range(0x207, 0x20a): HELPER[o] = 5
for o in range(0x20a, 0x20d): HELPER[o] = 6
for o in range(0x476, 0x479): HELPER[o] = 5
for o in range(0x479, 0x47c): HELPER[o] = 6
HELPER.update({0x4ea: 6, 0x4eb: 8, 0x4ee: 6, 0x4ef: 8})
for o in range(0x280, 0x286): HELPER[o] = 6
for base in (0x286, 0x289, 0x28c):
    HELPER[base] = 5; HELPER[base + 1] = 5; HELPER[base + 2] = 5
for o in range(0x28f, 0x292): HELPER[o] = 6
for o in range(0x292, 0x295): HELPER[o] = 8
for o in range(0x2b2, 0x2b8): HELPER[o] = 7
for o in range(0x2b8, 0x2be): HELPER[o] = 9

def read_var(pc):
    t = d[pc]
    if t in (10, 11): return ('TIMER%s' % 'AB'[t - 10]), pc + 1
    if 0x0c <= t <= 0x6b: return 'L%d' % (t - 0x0c), pc + 1
    if 0x6c <= t <= 0xcb: return 'L%d[L%d]' % (t - 0x6c, d[pc + 1]), pc + 3
    if 0xcc <= t <= 0xe5: return 'G%d' % ((t - 0xcc) * 256 + d[pc + 1]), pc + 2
    return 'G%d[L%d]' % ((t - 0xe6) * 256 + d[pc + 1], d[pc + 2]), pc + 4

def read_arg(pc):
    t = d[pc]
    if t == 1: return 0, pc + 1
    if t == 2: return 0.0, pc + 1
    if t == 3: return struct.unpack('<f', bytes([0, 0, 0, d[pc + 1]]))[0], pc + 2
    if t == 4: return struct.unpack('<f', bytes([0, 0, d[pc + 1], d[pc + 2]]))[0], pc + 3
    if t == 5: return struct.unpack('<f', bytes([0, d[pc + 1], d[pc + 2], d[pc + 3]]))[0], pc + 4
    if t == 6: return struct.unpack_from('<i', d, pc + 1)[0], pc + 5
    if t == 7: return struct.unpack_from('<b', d, pc + 1)[0], pc + 2
    if t == 8: return struct.unpack_from('<h', d, pc + 1)[0], pc + 3
    if t == 9: return round(struct.unpack_from('<f', d, pc + 1)[0], 4), pc + 5
    return read_var(pc)

def dis(pc, end, out=print, stop_bad=True):
    while pc < end:
        start = pc
        op16 = d[pc] | (d[pc + 1] << 8)
        pc += 2
        neg = op16 >> 15
        op = op16 & 0x7fff
        sh = T.get(op)
        if sh is None:
            out('%06x: ??? op %#x' % (start, op))
            if stop_bad: return start
            continue
        args = []
        if op == 0x5ae:
            # GOSUB with parameters: int8 count, a byte, int8 local base shift, target, then the values.
            nparams = struct.unpack_from('<b', d, pc)[0]
            shift = struct.unpack_from('<b', d, pc + 2)[0]
            pc += 3
            tgt, pc = read_arg(pc)
            vals = []
            for _ in range(max(0, nparams)):
                if d[pc] == 0:
                    pc += 1
                    break
                v, pc = read_arg(pc)
                vals.append(v)
            out('%06x: %sGOSUB_ARGS %s (shift %d) %s' % (start, 'NOT ' if neg else '', tgt, shift, vals))
            continue
        shape = sh['shape']
        if op in HELPER:
            shape = [('in', HELPER[op])]
        for kind, n in shape:
            if kind == 'in':
                n = n if n is not None else 1
                for _ in range(n):
                    if d[pc] == 0:
                        pc += 1
                        break
                    v, pc = read_arg(pc)
                    args.append(v)
            elif kind in ('out', 'var'):
                for _ in range(n or 1):
                    v, pc = read_var(pc)
                    args.append(v)
            elif kind == 'label':
                s = d[pc:pc + n].split(b'\0')[0]
                args.append('"%s"' % s.decode('latin-1'))
                pc += n
        nm = NAMES.get(op, 'op%03x' % op)
        out('%06x: %s%s %s' % (start, 'NOT ' if neg else '', nm, ', '.join(str(a) for a in args)))
    return pc

if __name__ == '__main__':
    a = int(sys.argv[1], 16); b = int(sys.argv[2], 16)
    dis(a, b)
