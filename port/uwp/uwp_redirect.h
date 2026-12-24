/* SPDX-License-Identifier: GPL-3.0-only */
/* OpenTricky for Xbox One (developer mode): included before every source of
 * the game (-include, port/uwp/toolchain.cmake).
 *
 * The functions below exist in a UWP process but answer for the wrong thing
 * there: "this module" is the shell's small executable, not the game (now a
 * DLL), and the executable's folder is the read-only package. They are
 * redirected to uwp_shims.c, which answers for the game's DLL and for the
 * app's own data folder. Functions that do not exist at all in a UWP process
 * (user32 and friends) need no redirection: uwp_shims.c defines them under
 * their own names. */
#ifndef OT_UWP_REDIRECT_H
#define OT_UWP_REDIRECT_H
#if defined(OT_UWP) && !defined(OT_UWP_NO_REDIRECT) && !defined(RC_INVOKED) && !defined(__cplusplus)
#include <windows.h>
#include <stdio.h>

HMODULE WINAPI ot_uwp_GetModuleHandleA(LPCSTR name);
HMODULE WINAPI ot_uwp_GetModuleHandleW(LPCWSTR name);
DWORD   WINAPI ot_uwp_GetModuleFileNameA(HMODULE m, LPSTR out, DWORD n);
DWORD   WINAPI ot_uwp_GetModuleFileNameW(HMODULE m, LPWSTR out, DWORD n);
HRSRC   WINAPI ot_uwp_FindResourceA(HMODULE m, LPCSTR name, LPCSTR type);
HGLOBAL WINAPI ot_uwp_LoadResource(HMODULE m, HRSRC r);
DWORD   WINAPI ot_uwp_SizeofResource(HMODULE m, HRSRC r);
LPWSTR  WINAPI ot_uwp_GetCommandLineW(void);
LPSTR   WINAPI ot_uwp_GetCommandLineA(void);
LPWSTR *WINAPI ot_uwp_CommandLineToArgvW(LPCWSTR cmd, int *n);
BOOL    WINAPI ot_uwp_GetMonitorInfoW(HMONITOR m, LPMONITORINFO mi);
BOOL    WINAPI ot_uwp_SystemParametersInfoW(UINT action, UINT n, PVOID p, UINT f);

/* Text conversion with the "system" code pages (CP_ACP, CP_OEMCP,
 * CP_THREAD_ACP): what they are in an app on the console is not the PC's
 * Windows-1252, and the Xbox kernel calls built on them (save folder names,
 * directory listings) need exactly that. uwp_shims.c converts as Latin-1
 * itself for those three and passes every other code page through. */
int WINAPI ot_uwp_WideCharToMultiByte(UINT cp, DWORD flags, LPCWCH w, int nw, LPSTR out, int nout, LPCCH def, LPBOOL used);
int WINAPI ot_uwp_MultiByteToWideChar(UINT cp, DWORD flags, LPCCH s, int ns, LPWSTR out, int nout);
#define WideCharToMultiByte ot_uwp_WideCharToMultiByte
#define MultiByteToWideChar ot_uwp_MultiByteToWideChar

/* The path a handle was opened with. On the console
 * GetFinalPathNameByHandleW does not give back a path the app can use (the
 * directory listings and the free-space query of the kernel layer are built
 * on it: no save was ever found, "Save failed"): uwp_shims.c remembers the
 * path of every CreateFileW and answers from that. */
HANDLE WINAPI ot_uwp_CreateFileW(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl);
DWORD  WINAPI ot_uwp_GetFinalPathNameByHandleW(HANDLE h, LPWSTR out, DWORD n, DWORD flags);
#undef CreateFile
#define CreateFileW ot_uwp_CreateFileW
#define GetFinalPathNameByHandleW ot_uwp_GetFinalPathNameByHandleW

#undef GetModuleHandle
#undef GetModuleFileName
#undef FindResource
#undef GetCommandLine
#define GetModuleHandleA    ot_uwp_GetModuleHandleA
#define GetModuleHandleW    ot_uwp_GetModuleHandleW
#define GetModuleHandle     ot_uwp_GetModuleHandleA
#define GetModuleFileNameA  ot_uwp_GetModuleFileNameA
#define GetModuleFileNameW  ot_uwp_GetModuleFileNameW
#define GetModuleFileName   ot_uwp_GetModuleFileNameA
#define FindResourceA       ot_uwp_FindResourceA
#define FindResource        ot_uwp_FindResourceA
#define LoadResource        ot_uwp_LoadResource
#define SizeofResource      ot_uwp_SizeofResource
#define GetCommandLineW     ot_uwp_GetCommandLineW
#define GetCommandLineA     ot_uwp_GetCommandLineA
#define GetCommandLine      ot_uwp_GetCommandLineA
#define CommandLineToArgvW  ot_uwp_CommandLineToArgvW
#undef GetMonitorInfo
#define GetMonitorInfoW     ot_uwp_GetMonitorInfoW
#undef SystemParametersInfo
#define SystemParametersInfoW ot_uwp_SystemParametersInfoW
/* An app container has no NUL device: freopen("NUL") would leave the stream closed. */
FILE *ot_uwp_freopen(const char *path, const char *mode, FILE *stream);
#define freopen             ot_uwp_freopen
/* the swap chain of the CoreWindow (uwp_swapchain.c) */
#define D3D11CreateDeviceAndSwapChain ot_uwp_D3D11CreateDeviceAndSwapChain

#endif
#endif
