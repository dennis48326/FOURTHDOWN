"""Which functions of another game's Xbox Live library are which: a first table for its module, from a game that has one.

    python live/find_functions.py <NFL's default.xbe> src/live.inc <the other default.xbe> [<its xbsymbols.txt>]

The library was linked into each game, so the code is the same and only addresses differ. A function's twin is the one with the
same instructions, followed through its jumps and calls ("code"); where that finds none, the one as far from a known neighbour
as here, with the same instructions at the top level ("place": look at it). What is left is for a look by hand. A library
function's place in the module is what it is called in the generated code: with the list of symbols, xdk_<name> where it has one.
The game's own code (challenges, news, errors) is not found by this. Needs capstone."""
import collections, hashlib, re, struct, sys
import capstone

MD = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
MD.detail = True
LIBRARY = ('XNET', 'XONLINE', 'XPP')
SPAN = 3000


class Program:
    def __init__(self, path):
        d = self.data = open(path, 'rb').read()
        base, = struct.unpack_from('<I', d, 0x104)
        count, = struct.unpack_from('<I', d, 0x11C)
        at, = struct.unpack_from('<I', d, 0x120)
        self.sections, self.known = {}, {}
        for i in range(count):
            _, va, _, raw, size, name = struct.unpack_from('<6I', d, at - base + i * 56)
            self.sections[d[name - base:name - base + 9].split(b'\0')[0].decode('latin1')] = (va, raw, size)

    def section(self, name):
        va, raw, size = self.sections.get(name, (0, 0, 0))
        return va, self.data[raw:raw + size]

    def read(self, a, n):
        for va, raw, size in self.sections.values():
            if va <= a < va + size:
                return self.data[raw + a - va:raw + min(a - va + n, size)]
        return b''

    def inside(self, a, names):
        return any(self.sections[n][0] <= a < self.sections[n][0] + self.sections[n][2] for n in names if n in self.sections)

    def print_of(self, a, depth=3):
        """A function's instructions without addresses, and those of what it calls."""
        key = (a, depth)
        if key in self.known:
            return self.known[key]
        self.known[key] = 'loop'
        out, end = [], a
        for i in MD.disasm(self.read(a, SPAN), a):
            if i.mnemonic[0] == 'j' or i.mnemonic == 'call':
                if i.operands and i.operands[0].type == capstone.x86.X86_OP_IMM:
                    to = i.operands[0].imm
                    if i.mnemonic == 'call' or (i.mnemonic == 'jmp' and not a <= to <= a + SPAN):
                        out.append(i.mnemonic + (self.print_of(to, depth - 1) if depth else '?'))
                    else:
                        out.append('%s+%x' % (i.mnemonic, to - a))
                        end = max(end, to)
                else:
                    out.append(i.mnemonic)
            else:
                out.append(i.mnemonic + re.sub(r'0x[0-9a-f]+', lambda m: '@' if 0x10000 <= int(m[0], 16) < 0x2000000 else m[0], i.op_str))
            if i.mnemonic in ('ret', 'jmp') and i.address >= end:
                break
        self.known[key] = hashlib.md5(';'.join(out).encode()).hexdigest()
        return self.known[key]

    def starts(self, names):
        """What is called or jumped to in these sections."""
        out = set()
        for name in names:
            va, code = self.section(name)
            for m in re.finditer(rb'(?=[\xe8\xe9](....))', code, re.S):
                to = va + m.start() + 5 + struct.unpack('<i', m[1])[0]
                if self.inside(to, names):
                    out.add(to)
            for m in re.finditer(rb'(?=\x8b\x0d....\xe9....)', code, re.S):     # mov ecx, [the library's object]; jmp
                out.add(va + m.start())
        return out


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    ours, module, theirs = Program(sys.argv[1]), open(sys.argv[2], encoding='utf-8').read(), Program(sys.argv[3])
    symbols = {}
    if len(sys.argv) > 4:
        for m in re.finditer(r'stdcall__(X\w+)\(.*= 0x(\w+)', open(sys.argv[4]).read()):
            symbols[int(m[2], 16)] = 'xdk_' + m[1]
    # The other game's functions by what they look like: called from anywhere, or in the library's row of short ones.
    look = {}
    for names in (LIBRARY, ('.text',)):
        look[names] = collections.defaultdict(list)
        starts = set(theirs.starts(names))
        if names == LIBRARY:
            va, code = theirs.section('.text')
            starts |= {t for m in re.finditer(rb'(?=[\xe8\xe9](....))', code, re.S)
                       for t in [va + m.start() + 5 + struct.unpack('<i', m[1])[0]] if theirs.inside(t, LIBRARY)}
        for a in sorted(starts):
            look[names][theirs.print_of(a)].append(a)

    rows, unknown = [], []
    for m in re.finditer(r'^LIVE_(\w+)\((\w+), (.*)$', module, re.M):
        a = re.search(r'[0-9A-F]{8}$', m[2])
        a = int(a[0], 16) if a else None
        if a is None:                       # xdk_...: the row's address is in the comment behind it
            c = re.search(r'/\* ([0-9A-F]{6,8})\b', m[3])
            a = int(c[1], 16) if c else None
        (rows if a else unknown).append((a, m[1], m[2], m[3]))
    rows.sort()
    twin, how = {}, {}
    for a, *_ in rows:
        names = LIBRARY if ours.inside(a, LIBRARY) else ('.text',)
        twin[a] = look[names].get(ours.print_of(a), [])
        how[a] = 'code' if len(twin[a]) == 1 else ''
    for _ in range(6):
        for i, (a, *_) in enumerate(rows):
            if how[a]:
                continue
            fits = set()
            for b, *_ in rows[max(0, i - 1):i + 2]:
                if b != a and how[b] and abs(b - a) < 0x80:
                    at = twin[b][0] + a - b
                    if theirs.print_of(at, 0) == ours.print_of(a, 0) and not any(how[c] and twin[c] == [at] for c in how):
                        fits.add(at)
            if len(fits) == 1:
                twin[a], how[a] = list(fits), 'place'
    for a, kind, name, rest in rows:
        if how[a]:
            at = twin[a][0]
            print('LIVE_%s(%s, %s%s' % (kind, symbols.get(at, 'sub_%08X' % at), rest, '     /* place */' if how[a] == 'place' else ''))
        else:
            print('// LIVE_%s(?, %s     %s here; %s' % (kind, rest, name, 'one of ' + ' '.join('%06X' % t for t in twin[a]) if twin[a] else 'not found'))
    for _, kind, name, rest in unknown:
        print('// LIVE_%s(?, %s     %s: no address in the table here' % (kind, rest, name))
    print('%d of %d found' % (sum(bool(h) for h in how.values()), len(rows) + len(unknown)), file=sys.stderr)


main()
