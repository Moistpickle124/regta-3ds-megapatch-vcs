#!/usr/bin/env python3
"""Blank the build machine's home folder out of a binary, keeping every
offset: newlib's assert strings carry the toolchain's absolute paths.
scrub.py <in> <out>; exits 1 if a path is still there afterwards."""
import re, sys

data = open(sys.argv[1], 'rb').read()
pat = re.compile(rb'/(?:Users|home)/[^/\x00]+/')
n = 0
def blank(m):
    global n
    n += 1
    return b'/' * len(m.group(0))
data = pat.sub(blank, data)
open(sys.argv[2], 'wb').write(data)
print(f'scrub: {n} path(s) blanked in {sys.argv[2]}')
sys.exit(1 if pat.search(data) else 0)
