"""Disassemble default.xbe at a VA: xdis.py <va> [count]."""
import struct, sys, capstone
XBE = r'Q:\Claude\2K\game_files\default.xbe'
d = open(XBE, 'rb').read()
base = struct.unpack_from('<I', d, 0x104)[0]
nsec, sech = struct.unpack_from('<II', d, 0x11C)
secs = []
for i in range(nsec):
    o = sech - base + i * 56
    _, va, vs, ra, rs = struct.unpack_from('<IIIII', d, o)
    secs.append((va, vs, ra, rs))
def read(va, n):
    for sva, vs, ra, rs in secs:
        if sva <= va < sva + rs:
            return d[ra + va - sva: ra + min(va - sva + n, rs)]
    raise SystemExit('VA not in file: %x' % va)
va = int(sys.argv[1], 16); cnt = int(sys.argv[2]) if len(sys.argv) > 2 else 40
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
for i, ins in enumerate(md.disasm(read(va, cnt * 15), va)):
    if i >= cnt: break
    print('%08X  %-24s %s %s' % (ins.address, ins.bytes.hex(), ins.mnemonic, ins.op_str))
    if ins.mnemonic == 'ret' and len(sys.argv) < 4: break
