import os, struct, sys, re
from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'gtalcs', 'gamefiles', 'android-libs', 'libGame.so')
elf = open(path, 'rb').read()
e_shoff, = struct.unpack_from('<Q', elf, 0x28)
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', elf, 0x3a)
secs = []
for i in range(e_shnum):
    o = e_shoff + i * e_shentsize
    name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from('<IIQQQQIIQQ', elf, o)
    secs.append((name, typ, flags, addr, off, size, link, info, align, entsize))
shstr = secs[e_shstrndx]
def secname(n):
    s = shstr[4] + n
    return elf[s:elf.index(b'\0', s)].decode()
syms = {}
for s in secs:
    if s[1] in (2, 11):  # SYMTAB / DYNSYM
        strsec = secs[s[6]]
        for j in range(s[5] // 24):
            o = s[4] + j * 24
            st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from('<IBBHQQ', elf, o)
            if st_value == 0: continue
            nm = elf[strsec[4] + st_name: elf.index(b'\0', strsec[4] + st_name)].decode(errors='replace')
            syms[nm] = (st_value, st_size)
# vaddr -> file offset via program headers
e_phoff, = struct.unpack_from('<Q', elf, 0x20)
e_phentsize, e_phnum = struct.unpack_from('<HH', elf, 0x36)
phs = []
for i in range(e_phnum):
    o = e_phoff + i * e_phentsize
    p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from('<IIQQQQQQ', elf, o)
    if p_type == 1: phs.append((p_vaddr, p_offset, p_filesz))
def v2o(v):
    for va, off, sz in phs:
        if va <= v < va + sz: return off + (v - va)
    return None
md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
def dis(va, size):
    o = v2o(va)
    for ins in md.disasm(elf[o:o+size], va):
        print(f'  0x{ins.address:06x}: {ins.mnemonic:8s} {ins.op_str}')
if __name__ == '__main__':
    pat = sys.argv[1]
    mode = sys.argv[2] if len(sys.argv) > 2 else 'list'
    for nm, (v, sz) in sorted(syms.items(), key=lambda x: x[1][0]):
        if re.search(pat, nm):
            print(f'{nm} @0x{v:x} size {sz}')
            if mode == 'dis': dis(v, min(sz, int(sys.argv[3]) if len(sys.argv) > 3 else 400))

# PLT resolution: stub 'adrp x16, page; ldr x17, [x16, #off]' -> GOT slot -> .rela.plt symbol
_rela_got = {}
def _load_rela():
    for s in secs:
        if s[1] == 4:  # RELA
            symtab = secs[s[6]]
            strsec = secs[symtab[6]]
            for j in range(s[5] // 24):
                r_offset, r_info, r_addend = struct.unpack_from('<QQq', elf, s[4] + j * 24)
                si = r_info >> 32
                if si == 0: continue
                st_name, = struct.unpack_from('<I', elf, symtab[4] + si * 24)
                nm = elf[strsec[4] + st_name: elf.index(b'\0', strsec[4] + st_name)].decode(errors='replace')
                _rela_got[r_offset] = nm
_load_rela()
def plt_name(va):
    o = v2o(va)
    ins = list(md.disasm(elf[o:o+8], va))
    if len(ins) < 2 or ins[0].mnemonic != 'adrp': return None
    page = int(ins[0].op_str.split('#')[1], 16)
    off = int(ins[1].op_str.split('#')[1].rstrip(']'), 16)
    return _rela_got.get(page + off)
