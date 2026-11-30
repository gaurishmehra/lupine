#!/usr/bin/env python3
"""Copy the DT_NEEDED closure of some libraries out of an assembled tree.

usage: prune.py TREE OUT ROOT [ROOT ...]

ROOT may be a soname ("libGLES_mali.so") or a path to a binary; either way the
transitive DT_NEEDED set is followed and only those files are copied, each at
the same relative path it had in TREE so the result can be chrooted into.
"""
import os
import shutil
import subprocess
import sys


def rel_parts(path, tree):
    return len(os.path.relpath(path, tree).split(os.sep))


def scan(tree):
    have, info, rel = {}, {}, {}
    for base, _, files in os.walk(tree):
        for f in files:
            if ".so" not in f:
                continue
            p = os.path.join(base, f)
            if os.path.islink(p) or not os.path.isfile(p):
                continue
            out = subprocess.run(["readelf", "-d", p], capture_output=True, text=True).stdout
            soname, needed = None, []
            for line in out.splitlines():
                if "(SONAME)" in line:
                    soname = line.split("[")[1].rstrip("]")
                elif "(NEEDED)" in line:
                    needed.append(line.split("[")[1].rstrip("]"))
            key = soname or f
            info[key] = needed
            # A soname can exist at several paths (Android keeps pre-APEX copies
            # in lib64/bootstrap). Keep the shallowest one: the linker only
            # searches the directory itself, never the nested copy.
            prev = have.get(key)
            if prev is None or rel_parts(p, tree) < rel_parts(prev, tree):
                have[key] = p
                rel[key] = os.path.relpath(p, tree)
            have.setdefault(f, p)
    return have, info, rel


def needed_of(path):
    out = subprocess.run(["readelf", "-d", path], capture_output=True, text=True).stdout
    return [line.split("[")[1].rstrip("]") for line in out.splitlines() if "(NEEDED)" in line]


def main(argv):
    if len(argv) < 4:
        print(__doc__)
        return 2
    tree, outdir, roots = argv[1], argv[2], argv[3:]
    have, info, rel = scan(tree)

    keep = set()
    for r in roots:
        queue = needed_of(r) if os.path.isfile(r) else [r]
        if os.path.isfile(r):
            # the root itself is shipped by the caller, only its deps come from the tree
            pass
        while queue:
            cur = queue.pop(0)
            if cur in keep:
                continue
            keep.add(cur)
            queue.extend(n for n in info.get(cur, []) if n not in keep)

    if os.path.isdir(outdir):
        shutil.rmtree(outdir)
    total, missing = 0, []
    for k in sorted(keep):
        src = have.get(k)
        if not src:
            missing.append(k)
            continue
        dst = os.path.join(outdir, rel[k])
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(src, dst)
        total += os.path.getsize(dst)

    print("prune: kept %d libraries, %.1f MB" % (len(keep) - len(missing), total / 1e6))
    if missing:
        print("prune: MISSING %s" % ", ".join(missing))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
