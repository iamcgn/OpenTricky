#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""OpenTricky for Xbox One (developer mode): refuses a game DLL that imports
from a DLL the console may not have.

  python port/uwp/check_imports.py <ssx_tricky.dll> --llvm-mingw <dir>

A missing import keeps the whole DLL from loading, with no message. Allowed:
the API sets (api-ms-win-*), Direct3D 11 and the shader compiler. Everything
else is either defined in uwp_shims.c or found at run time (XInput, XAudio2).
"""
import argparse, os, re, subprocess, sys

ALLOWED = re.compile(r"^(api-ms-win-[a-z0-9-]+|d3d11|dxgi|d3dcompiler_47)\.dll$", re.I)

ap = argparse.ArgumentParser()
ap.add_argument("dll")
ap.add_argument("--llvm-mingw", default=os.environ.get("LLVM_MINGW", ""))
a = ap.parse_args()
out = subprocess.check_output([os.path.join(a.llvm_mingw, "bin", "llvm-readobj.exe"), "--coff-imports", a.dll],
                              universal_newlines=True)
names = sorted(set(re.findall(r"^\s*Name:\s*(\S+)", out, re.M)), key=str.lower)
bad = [n for n in names if not ALLOWED.match(n)]
print("imports: %d DLLs, %d not allowed" % (len(names), len(bad)))
for n in bad:
    print("   " + n)
sys.exit(1 if bad else 0)
