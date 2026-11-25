# Builds an LCS (Android) script opcode -> argument shape table from libGame's CRunningScript
# ProcessCommandsXToY handlers.
import os, sys, re, json
OUT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scratch', 'scm')
os.makedirs(OUT_DIR, exist_ok=True)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lcs_elf as sym
from lcs_elf import syms, md, elf, v2o

def plt(a):
    try:
        return sym.plt_name(a) or ''
    except Exception:
        return ''

funcs = sorted((v, n, s) for n, (v, s) in syms.items() if 'CRunningScript' in n and 'ProcessCommands' in n)
table = {}
for fv, fn, fs in funcs:
    o = v2o(fv)
    ins = list(md.disasm(elf[o:o + fs], fv))
    base = 0; cnt = None; tbl = None; jbase = None; esz = 2; adrp = {}
    for x in ins[:60]:
        if x.mnemonic == 'sub' and re.match(r'w8, w1, #', x.op_str):
            base = int(x.op_str.split('#')[1], 0)
        elif x.mnemonic == 'cmp' and cnt is None and re.match(r'w(1|8), #', x.op_str):
            cnt = int(x.op_str.split('#')[1], 0) + 1
        elif x.mnemonic == 'adrp':
            r, im = x.op_str.split(', '); adrp[r] = int(im.lstrip('#'), 16)
        elif x.mnemonic == 'add' and tbl is None:
            m = re.match(r'(x\d+), (x\d+), #(0x[0-9a-f]+)$', x.op_str)
            if m and m.group(2) in adrp: tbl = adrp[m.group(2)] + int(m.group(3), 16)
        elif x.mnemonic == 'adr' and jbase is None:
            jbase = int(x.op_str.split('#')[1], 16)
        elif x.mnemonic == 'ldrb' and tbl and jbase and '[x9' in x.op_str:
            esz = 1
        elif x.mnemonic == 'br':
            break
    idx = {x.address: i for i, x in enumerate(ins)}
    to = v2o(tbl)
    for k in range(cnt):
        off = elf[to + k] if esz == 1 else int.from_bytes(elf[to + 2 * k:to + 2 * k + 2], 'little')
        h = jbase + off * 4
        op = base + k
        # walk
        shape = []
        w2 = None
        pc_reg = None
        seen = 0
        i = idx.get(h)
        steps = 0
        visited = set()
        ipregs = {}
        ipptr = set()
        while i is not None and steps < 400:
            x = ins[i]; steps += 1
            if x.address in visited: break
            visited.add(x.address)
            m = re.match(r'w2, #(0x[0-9a-f]+|\d+)$', x.op_str)
            if x.mnemonic == 'mov' and m:
                w2 = int(m.group(1), 0)
            if x.mnemonic == 'mov' and x.op_str == 'w2, wzr':
                w2 = 0
            if x.mnemonic == 'bl':
                t = int(x.op_str.lstrip('#'), 16)
                n = plt(t)
                if 'CollectParameters' in n:
                    shape.append(('in', w2))
                elif 'StoreParameters' in n:
                    shape.append(('out', w2))
                elif 'GetPointerToScriptVariable' in n:
                    shape.append(('var', 1))
                elif 'CollectNextParameterWithoutIncreasingPC' in n:
                    shape.append(('peek', 0))
            if x.mnemonic == 'add':
                m = re.match(r'(x\d+), x19, #0x20$', x.op_str)
                if m: ipptr.add(m.group(1))
            if x.mnemonic == 'ldr':
                m = re.match(r'(w\d+), \[x19, #0x20\]$', x.op_str)
                if m: ipregs[m.group(1)] = 0
                m = re.match(r'(w\d+), \[(x\d+), #0x20\]!$', x.op_str)
                if m and m.group(2) == 'x20' or (m and m.group(2) not in ('x19',)):
                    ipregs[m.group(1)] = 0
                    ipptr.add(m.group(2))
                m = re.match(r'(w\d+), \[(x\d+)\]$', x.op_str)
                if m and m.group(2) in ipptr: ipregs[m.group(1)] = 0
            if x.mnemonic == 'add':
                m = re.match(r'(w\d+), (w\d+), #(0x[0-9a-f]+|\d+)$', x.op_str)
                if m and m.group(2) in ipregs:
                    ipregs[m.group(1)] = ipregs[m.group(2)] + int(m.group(3), 0)
            if x.mnemonic == 'str':
                m = re.match(r'(w\d+), \[x19, #0x20\]$', x.op_str) or                     (lambda mm: mm if mm and mm.group(2) in ipptr else None)(re.match(r'(w\d+), \[(x\d+)\]$', x.op_str))
                if m and ipregs.get(m.group(1)):
                    shape.append(('label', ipregs[m.group(1)]))
                    ipregs = {}
            if x.mnemonic == 'ret':
                break
            if x.mnemonic == 'b':
                t = int(x.op_str.lstrip('#'), 16)
                if t in idx:
                    i = idx[t]
                    continue
                break
            i += 1
        table[op] = {'h': hex(h), 'shape': shape}
json.dump(table, open(os.path.join(OUT_DIR, 'optable.json'), 'w'))
print(len(table))
for op in (0, 1, 2, 3, 4, 0x4d, 0xd6, 0x5ab, 0x5c, 0x5d):
    print(hex(op), table.get(op))
