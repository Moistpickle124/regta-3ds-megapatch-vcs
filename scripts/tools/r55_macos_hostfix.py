# Host fixes for building GCC 10.2.0 (devkitARM r55) on Apple Silicon macOS.
# Used by scripts/tools/build-r55-macos-arm64.sh; safe to run more than once.
#   usage: python3 -I r55_macos_hostfix.py <gcc-10.2.0 source dir>
# Neither change affects the ARM code the compiler generates: they only let
# the compiler itself build and link on an arm64 Mac.
import sys

src = sys.argv[1]

# 1. Apple's libc++ headers use toupper/tolower as member names, which GCC 10's
#    safe-ctype.h macros break: include the C++ headers first (as GCC 11 does).
p = src + "/gcc/system.h"
s = open(p).read()
start = s.index("#ifdef __cplusplus\n#if defined (INCLUDE_ALGORITHM)")
end = s.index("# include <utility>\n#endif\n", start) + len("# include <utility>\n#endif\n")
block = s[start:end]
if start > s.index('#include "safe-ctype.h"'):
    s = s.replace(block, "", 1)
    s = s.replace('#include "safe-ctype.h"', block + '\n#include "safe-ctype.h"', 1)
    open(p, "w").write(s)
    print("system.h: C++ headers moved above safe-ctype.h")

# 2. GCC 10 has no host hooks for arm64 macOS (only i386/ppc Darwin hosts
#    define host_hooks, so cc1 fails to link): use the generic ones there.
p = src + "/gcc/config.host"
s = open(p).read()
old = '''  powerpc-*-darwin*)
    out_host_hook_obj="${out_host_hook_obj} host-ppc-darwin.o"'''
new = '''  aarch64-*-darwin* | arm64-*-darwin*)
    out_host_hook_obj=host-default.o
    ;;
''' + old
if "aarch64-*-darwin* | arm64-*-darwin*" not in s:
    s = s.replace(old, new, 1)
    open(p, "w").write(s)
    print("config.host: generic host hooks for arm64 Darwin")
