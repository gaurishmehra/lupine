#!/usr/bin/env python3
"""Minimal liblp (Android dynamic partitions) tool: list and extract logical
partitions from a super image, without lpunpack.

usage:
  lpparse.py super.img                 # list partitions
  lpparse.py super.img vendor          # show extents of vendor
  lpparse.py super.img vendor out.img  # carve vendor into out.img
"""
import struct
import sys

RESERVED = 4096
META_OFF = RESERVED * 3          # geometry + backup geometry, then metadata
GEOM_MAGIC = 0x616C4467
META_MAGIC = 0x414C5030
DESC_OFF = 80                    # LpMetadataHeader.tables[] offset


def load(path):
    d = open(path, 'rb').read(RESERVED * 3 + 65536)
    magic, = struct.unpack_from('<I', d, RESERVED)
    if magic != GEOM_MAGIC:
        sys.exit('bad geometry magic %#x' % magic)
    struct_size, = struct.unpack_from('<I', d, RESERVED + 4)
    max_size, slots, block = struct.unpack_from('<III', d, RESERVED + struct_size - 12)

    magic, major, minor, hsize = struct.unpack_from('<IHHI', d, META_OFF)
    if magic != META_MAGIC:
        sys.exit('bad metadata magic %#x' % magic)
    tables_size, = struct.unpack_from('<I', d, META_OFF + 44)

    desc = META_OFF + DESC_OFF
    p_off, p_num, p_es = struct.unpack_from('<III', d, desc)
    e_off, e_num, e_es = struct.unpack_from('<III', d, desc + 12)
    base = META_OFF + hsize

    parts = {}
    for i in range(p_num):
        b = base + p_off + i * p_es
        name = d[b:b + 36].split(b'\0')[0].decode()
        attrs, first, num, grp = struct.unpack_from('<IIII', d, b + 36)
        ex = []
        for j in range(num):
            eb = base + e_off + (first + j) * e_es
            nsec, ttype, tdata, tsrc = struct.unpack_from('<QIQI', d, eb)
            ex.append((nsec, ttype, tdata, tsrc))
        parts[name] = ex
    return parts, (major, minor, max_size, slots, block)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    parts, info = load(sys.argv[1])
    major, minor, max_size, slots, block = info
    print('metadata v%d.%d max_size=%d slots=%d block=%d' %
          (major, minor, max_size, slots, block))

    if len(sys.argv) == 2:
        for name, ex in parts.items():
            total = sum(x[0] for x in ex)
            print('%-16s %8.1f MB  extents=%d' % (name, total * 512 / 1e6, len(ex)))
        return

    name = sys.argv[2]
    if name not in parts:
        sys.exit('no partition %r' % name)
    ex = parts[name]
    print('%s: %d extents, %.1f MB' % (name, len(ex), sum(x[0] for x in ex) * 512 / 1e6))
    for nsec, ttype, tdata, tsrc in ex:
        print('  sectors=%-9d data_sector=%-10d type=%d src=%d' % (nsec, tdata, ttype, tsrc))

    if len(sys.argv) > 3:
        out = sys.argv[3]
        src = open(sys.argv[1], 'rb')
        with open(out, 'wb') as w:
            for nsec, ttype, tdata, tsrc in ex:
                src.seek(tdata * 512)
                left = nsec * 512
                while left:
                    chunk = src.read(min(left, 1 << 24))
                    if not chunk:
                        sys.exit('short read')
                    w.write(chunk)
                    left -= len(chunk)
        print('wrote', out, '%.1f MB' % (sum(x[0] for x in ex) * 512 / 1e6))


if __name__ == '__main__':
    main()
