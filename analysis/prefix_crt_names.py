"""Prefix Ghidra-merged C runtime names with crt_ so they cannot clash with
the host C library's declarations (e.g. flushall in stdio.h)."""
import json, os
p = 'tools/disasm/output/functions.json'
f = json.load(open(p))
n = 0
for x in f:
    nm = x['name']
    if not nm.startswith(('sub_', 'xdk_', 'crt_')) and nm != 'xbe_entry_point':
        x['name'] = 'crt_' + nm
        n += 1
json.dump(f, open(p + '.tmp', 'w'), indent=1)
os.replace(p + '.tmp', p)
print('prefixed', n)
