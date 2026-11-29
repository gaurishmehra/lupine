#!/usr/bin/env python3
"""Append kernel params to the DTB bootargs and rewrap in the MTK DTO container.
usage:  python3 /tmp/addparam.py [param ...]     # accumulate
        python3 /tmp/addparam.py --reset         # clear params, write pristine copy
        python3 /tmp/addparam.py --list
Output: /tmp/dto-param.dtb   (input base stays /tmp/dto-probe.dtb)
"""
import re, struct, subprocess, sys

BASE = '/tmp/dto-probe.dtb'
ACC = '/tmp/dto-params.txt'
OUT = '/tmp/dto-param.dtb'

try:
    params = open(ACC).read().split()
except FileNotFoundError:
    params = []

args = sys.argv[1:]
if '--list' in args:
    print(' '.join(params) or '(none)')
    sys.exit(0)
if '--reset' in args:
    params = []
else:
    params += [p for p in args if p not in params]

d = open(BASE, 'rb').read()
hdr = bytearray(d[:0x40])
fdt = d[0x40:]

dts = subprocess.run(['dtc', '-q', '-I', 'dtb', '-O', 'dts', '-'],
                     input=fdt, capture_output=True, check=True).stdout.decode()
if params:
    extra = ' '.join(params)
    dts, n = re.subn(r'bootargs = "([^"]*)"',
                     lambda m: 'bootargs = "%s %s"' % (m.group(1).strip(), extra),
                     dts, count=1)
    if n != 1:
        sys.exit('no /chosen bootargs found')
new = subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-'],
                     input=dts.encode(), capture_output=True, check=True).stdout

struct.pack_into('>I', hdr, 0x04, 0x40 + len(new))
struct.pack_into('>I', hdr, 0x20, len(new))
struct.pack_into('>I', hdr, 0x24, 0x40)
open(OUT, 'wb').write(bytes(hdr) + new)
open(ACC, 'w').write(' '.join(params))
print('%s: %d bytes, params: %s' % (OUT, 0x40 + len(new), ' '.join(params) or '(none)'))
