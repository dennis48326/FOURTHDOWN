"""Write XbSymbolDatabase names (as xdk_<name>) into functions.json.
Functions called from game .text into the D3D section keep sub_ names:
they are replaced by hand in nfl2k5/src (recomp --exclude-manual)."""
import json, os, re, sys
FUNCS = 'xboxrecomp/tools/disasm/output/functions.json'
syms = {}
for l in open('analysis/xbsymbols.txt'):
    m = re.match(r'(\w+?)__FUN__\w+?__(\w+)\(', l)
    a = re.search(r'= 0x([0-9a-f]+)$', l.strip())
    if m and a:
        syms[int(a.group(1), 16)] = 'xdk_' + m.group(2)
f = json.load(open(FUNCS))
iv = lambda v: int(v, 16) if isinstance(v, str) else v
keep = set()
for fn in f:
    if 0x11000 <= iv(fn['start']) < 0x420120:
        for t in fn['calls_to']:
            if 0x420120 <= iv(t) < 0x44318C:
                keep.add(iv(t))
used = set(fn['name'] for fn in f)
n = 0
for fn in f:
    s = iv(fn['start'])
    if s in syms and s not in keep and fn['name'].startswith('sub_'):
        name = syms[s]
        if name in used:
            name += '_%08X' % s
        used.add(name); fn['name'] = name; n += 1
tmp = FUNCS + '.tmp'
json.dump(f, open(tmp, 'w'), indent=1)
os.replace(tmp, FUNCS)
print('renamed', n, 'kept sub_ for', len(keep), 'D3D entry points')
