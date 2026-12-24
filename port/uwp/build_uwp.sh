#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# OpenTricky for Xbox One (developer mode) -- builds the UWP package.
#
#   LLVM_MINGW=/c/path/to/llvm-mingw port/uwp/build_uwp.sh ["path/to/SSX Tricky (USA).iso"] [out-dir]
#
# Needs: llvm-mingw (github.com/mstorsjo/llvm-mingw, the ucrt-x86_64 zip), CMake,
# Ninja, Python with capstone, numpy and pillow, GNU objdump on PATH (the
# translation's passes), and Visual Studio's C++ tools with the Windows 10 SDK
# (the shell, makeappx, signtool). Run from Git Bash or MSYS2, from a short path.
# Result: <out-dir>/pkg/OpenTricky-<version>-xbox.msix. See port/uwp/README.md.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
ISO="${1:-}"
OUT="${2:-$ROOT/build-uwp}"
: "${LLVM_MINGW:?set LLVM_MINGW to the llvm-mingw folder}"
W() { cygpath -m "$1" 2>/dev/null || echo "$1"; }
cd "$ROOT"

if [ -n "$ISO" ]; then
    echo "== [1/5] reading your disc image"
    python port/tools/extract_iso.py "$ISO" game_files
fi
[ -f game_files/default.xbe ] || { echo "usage: build_uwp.sh \"path/to/SSX Tricky (USA).iso\" [out-dir]"; exit 2; }
if [ -n "$ISO" ] || [ ! -f port/src/recomp/gen/recomp_dispatch.c ]; then
    echo "== [2/5] translating the game (about 3 minutes)"
    mkdir -p build
    PYTHON=python bash port/tools/fork_regen.sh
fi

echo "== [3/5] compiling the game for UWP (ssx_tricky.dll)"
FLAGS="-UWINAPI_FAMILY -DWINAPI_FAMILY=WINAPI_FAMILY_DESKTOP_APP -UUNICODE -DOT_UWP=1 -Wno-error=int-conversion"
[ -f "$OUT/game/CMakeCache.txt" ] || cmake -S port -B "$OUT/game" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -g -DNDEBUG" -DCMAKE_C_FLAGS="$FLAGS" \
    -DCMAKE_TOOLCHAIN_FILE="$(W "$ROOT/port/uwp/toolchain.cmake")" -DLLVM_MINGW="$(W "$LLVM_MINGW")"
cmake --build "$OUT/game"
python port/uwp/check_imports.py "$OUT/game/ssx_tricky.dll" --llvm-mingw "$(W "$LLVM_MINGW")"

echo "== [4/5] compiling the shell (OpenTricky.exe, MSVC)"
mkdir -p "$OUT/shell"
cmd //c "$(W "$ROOT/port/uwp/shell/build_shell.bat" | sed 's|/|\\|g') $(W "$OUT/shell" | sed 's|/|\\|g')"

echo "== [5/5] the package"
python port/uwp/package.py --game "$OUT/game/ssx_tricky.dll" --shell "$OUT/shell/OpenTricky.exe" \
    --out "$OUT/pkg" --llvm-mingw "$(W "$LLVM_MINGW")" --pack
echo "Please don't share your build: point people to the releases instead."
