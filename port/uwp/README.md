# OpenTricky on Xbox One (developer mode)

An experimental UWP build of the offline game for an Xbox One, One S/X or Series console in
**developer mode**. It is the PC build's own code: the game is compiled as `ssx_tricky.dll`
with llvm-mingw, and a small C++/WinRT shell (`shell/App.cpp`) owns the console's window and
loads it. There is no launcher on the console; the game reads `settings.ini` as on the PC.

> **You need your own game**, as on the PC: a disc image of your own *SSX Tricky* (Xbox, USA).
> Nothing of the game is in the package. Please don't share your build.

**Status:** runs on a Windows 10/11 PC as a UWP app (intro videos, title screen, sound).
**Not yet tested on a console**: speed on the Xbox One's CPU is unknown.

## Build

```bash
LLVM_MINGW=/c/path/to/llvm-mingw port/uwp/build_uwp.sh "/c/path/to/SSX Tricky (USA).iso"
```

The result is `build-uwp/pkg/OpenTricky-<version>-xbox.msix`, signed with a certificate made
on the spot. The script's header lists the tools it needs.

## Install on the console

1. Put the console in developer mode (the *Xbox Dev Mode* app) and open the **Xbox Device Portal**
   address it shows, from a browser on your PC.
2. *My games & apps* > **Add** > choose the `.msix` > *Next* > *Start*.
3. In Dev Home on the console, highlight OpenTricky, press *View* > **View details** and set
   **App type** to **Game** (an "App" gets too little memory and GPU).
4. Start OpenTricky once. It says no disc image was found and creates its data folder.
5. In the Device Portal: *File explorer* > *LocalAppData* > *OpenTricky.Xbox_…* > *LocalState*,
   and upload your disc image there (any name ending in `.iso` or `.xiso`; about 3 GB).
6. Start OpenTricky again.

`settings.ini`, the saves (under `My Games\`), `startup.log` and `SSX Tricky.log` are in the same
*LocalState* folder; edit `settings.ini` there to change a setting ([opentricky.com/settings](https://opentricky.com/settings)).

## Try it on the PC first

With *Developer Mode* on in Windows' settings:

```powershell
Add-AppxPackage -Register build-uwp\pkg\layout\AppxManifest.xml
```

then copy your disc image into `%LOCALAPPDATA%\Packages\OpenTricky.Xbox_…\LocalState` (copy,
not a hard link: the app must be allowed to read it) and start *OpenTricky* from the Start menu.

## What is different from the PC build

- Offline only, Xbox controllers only (XInput; SDL3 has no UWP backend), no launcher,
  no crash-report window, no display mode switching.
- `port/uwp/toolchain.cmake` links against the UWP API sets alone; `uwp_shims.c` stands in for
  the desktop functions that do not exist there and `check_imports.py` refuses any other import.
- `xboxrecomp/src/platform/mmio_emul.h`: the MMIO trap handlers also understand the
  instructions clang emits (they knew GCC's only).

## Xbox One performance notes (measured on the console, scripted race)

Busy race scenes: 17 fps with the PC defaults at first, about 36 fps after the
settings and pacing work, 57 fps average now (65 of 70 two-second windows at
59 fps or more, lowest 49) with every visual option on. What got it there, in
the order it was found:

| Step | fps |
|---|---|
| PC defaults | 17 |
| `XBOX_PRESENT_GRID=0`, fast `memcpy`/`memcmp` (uwp_mem.c), two native rider functions (native_fast.c) | 36 |
| Flat guest memory (`OT_FLAT_MEM`) + small code (`OT_SMALL_CODE`) | 35 (game logic 2x faster; the pump thread became the only limit) |
| Direct3D context on a second thread (d3d8_ctxproxy.c) | 42 |
| Profile-guided optimisation | 53 |
| Vertex data copied by the second thread straight from title memory | 57 |

- **Code size is what this CPU (Jaguar, 32 KB instruction cache) is sensitive
  to.** The translated code checked every memory access for the two RAM
  aliases (0x80000000, 0xF0000000); `OT_FLAT_MEM` maps the aliases as real
  views (placeholders, replaced atomically: xbox_flat_aliases) and drops the
  checks, which took the code from 31 MB to 8 MB. `OT_SMALL_CODE` builds the
  chunks with `-Os` and without the `RECOMP_LOC` probes.
- **Profile-guided optimisation**: build with `-fprofile-generate
  -DOT_PGO_GEN=1` (and `-lclang_rt.profile-x86_64`), run a race on the PC with
  `XBOX_PGO_DUMP=<seconds>` in env.txt, `llvm-profdata merge` the
  `ot.profraw` it leaves in LocalState, then build with `-fprofile-use=`.
  Record again after changing the chunks or the runtime much.
- **d3d8_ctxproxy.c** (`XBOX_CTX_THREAD=0` turns it off, `XBOX_CTX_REF=0` the
  by-reference copies, `XBOX_CTX_LOG=1` logs): the pump records its context
  calls, a worker replays them. Reads of state are answered from tables; any
  method not recorded waits for the worker first. The pump waits for the
  worker before it acknowledges the push buffer (GET), which is what lets the
  worker read vertex data from title memory.
- The memory layout first asks for a free 4 GB range of its own; with the base
  the OS chose, a mirror slot collided with other allocations about one start
  in ten.
- Neutral or worse, measured: LTO and `-mtune=btver2` alone, registers as
  locals or through a pointer (tools/reglocal.py), non-volatile guest memory
  (`OT_FAST_MEM`), `-Os` for the runtime, `-O2` instead of `-Os` for the
  chunks under PGO, the original rider detail switching, lighter visual
  settings (none of them is the limit any more).
- The "smoothing extras" settings group (SmoothLegs, SmoothTerrainSeams,
  LightmapSmoothing) cost about 5 fps before this work and is still off.
