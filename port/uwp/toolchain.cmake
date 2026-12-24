# SPDX-License-Identifier: GPL-3.0-only
# OpenTricky for Xbox One (developer mode): llvm-mingw's UWP target.
#   cmake -S port -B build-uwp -G Ninja -DCMAKE_TOOLCHAIN_FILE=port/uwp/toolchain.cmake -DLLVM_MINGW=<dir>
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
if(NOT LLVM_MINGW)
    set(LLVM_MINGW "$ENV{LLVM_MINGW}")
endif()
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES LLVM_MINGW)
set(_p "${LLVM_MINGW}/bin/x86_64-w64-mingw32uwp")
set(CMAKE_C_COMPILER   "${_p}-clang.exe")
set(CMAKE_CXX_COMPILER "${_p}-clang++.exe")
set(CMAKE_RC_COMPILER  "${_p}-windres.exe")
set(CMAKE_AR           "${LLVM_MINGW}/bin/llvm-ar.exe" CACHE FILEPATH "")
set(CMAKE_RANLIB       "${LLVM_MINGW}/bin/llvm-ranlib.exe" CACHE FILEPATH "")
set(CMAKE_FIND_ROOT_PATH "${LLVM_MINGW}/x86_64-w64-mingw32")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(OT_UWP ON CACHE BOOL "Build for UWP (Xbox One developer mode)" FORCE)
# The UWP wrapper hides every desktop declaration (WINAPI_FAMILY_APP). The
# port keeps the desktop declarations visible and is held to the UWP rules at
# link time instead: port/uwp/check_imports.py refuses any import that is not
# an API set (or a DLL the console has), and port/uwp/uwp_shims.c stands in
# for what is missing (user32 and friends).
set(CMAKE_C_FLAGS_INIT   "-UWINAPI_FAMILY -DWINAPI_FAMILY=WINAPI_FAMILY_DESKTOP_APP -UUNICODE -DOT_UWP=1")
set(CMAKE_CXX_FLAGS_INIT "-UWINAPI_FAMILY -DWINAPI_FAMILY=WINAPI_FAMILY_DESKTOP_APP -UUNICODE -DOT_UWP=1")
# No desktop import library at all: the driver's defaults (advapi32, shell32,
# user32, kernel32, msvcrt) are left out and windowsapp + ucrtapp stand alone.
# A function no API set offers is then either defined in port/uwp/uwp_shims.c
# or a link error -- never a silent import the console cannot resolve.
set(_ot_rt "-lmingw32 -lclang_rt.builtins-x86_64 -lunwind -lmoldname -lmingwex -lwindowsapp -lucrtapp")
set(CMAKE_C_STANDARD_LIBRARIES   "${_ot_rt} ${_ot_rt}" CACHE STRING "" FORCE)
set(CMAKE_CXX_STANDARD_LIBRARIES "${_ot_rt} ${_ot_rt}" CACHE STRING "" FORCE)
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-Wl,--error-limit=0 -nodefaultlibs -L${LLVM_MINGW}/lib/clang/23/lib/windows")
