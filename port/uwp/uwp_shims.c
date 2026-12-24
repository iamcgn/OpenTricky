/* SPDX-License-Identifier: GPL-3.0-only */
/* OpenTricky for Xbox One (developer mode): the desktop functions a UWP
 * process does not have.
 *
 * The game's link takes nothing from user32, shell32, winmm or psapi
 * (port/uwp/toolchain.cmake): every function of theirs the code still calls
 * is defined here, under its own name. Most are the window's: there is no
 * HWND in a UWP process, so the game is given a made-up one and each
 * question about it is answered from the CoreWindow the shell holds
 * (uwp_host.h). The window's messages never come: the shell dispatches them
 * on its own thread. */
#define OT_UWP_NO_REDIRECT
#include <windows.h>
#include <shlobj.h>
#include <mmsystem.h>
#include <xinput.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>
#include "uwp_host.h"

#pragma clang diagnostic ignored "-Winconsistent-dllimport"
#pragma clang diagnostic ignored "-Wunused-parameter"

extern IMAGE_DOS_HEADER __ImageBase;
#define SELF ((HMODULE)&__ImageBase)

static const OtUwpHost *s_host;
void ot_uwp_host_set(const OtUwpHost *host) { s_host = host; }
const OtUwpHost *ot_uwp_host(void) { return s_host; }

/* The made-up window and monitor. */
#define FAKE_HWND     ((HWND)(UINT_PTR)0x0715CAFE)
#define FAKE_MONITOR  ((HMONITOR)(UINT_PTR)0x0715CAFF)
HWND ot_uwp_hwnd(void) { return FAKE_HWND; }

static void win_size(LONG *w, LONG *h)
{
    unsigned uw = 1920, uh = 1080;
    if (s_host && s_host->window_size) s_host->window_size(&uw, &uh);
    *w = (LONG)uw; *h = (LONG)uh;
}
static int quitting(void) { return s_host && s_host->quit_requested && s_host->quit_requested(); }
static int visible(void)  { return !s_host || !s_host->visible || s_host->visible(); }

/* -- this module, its folder, its resources, its command line ----------- */

HMODULE WINAPI ot_uwp_GetModuleHandleA(LPCSTR name) { return name ? GetModuleHandleA(name) : SELF; }
HMODULE WINAPI ot_uwp_GetModuleHandleW(LPCWSTR name) { return name ? GetModuleHandleW(name) : SELF; }

/* "The executable" is "SSX Tricky.exe" in the app's data folder: settings.ini,
 * the saves, the logs and a relative disc image all live beside it. */
DWORD WINAPI ot_uwp_GetModuleFileNameW(HMODULE m, LPWSTR out, DWORD n)
{
    int k;
    if (m && m != SELF) return GetModuleFileNameW(m, out, n);
    if (!s_host || !s_host->data_dir || !n) return 0;
    k = _snwprintf(out, n, L"%ls\\SSX Tricky.exe", s_host->data_dir);
    if (k < 0 || (DWORD)k >= n) { out[n - 1] = 0; SetLastError(ERROR_INSUFFICIENT_BUFFER); return n; }
    return (DWORD)k;
}
DWORD WINAPI ot_uwp_GetModuleFileNameA(HMODULE m, LPSTR out, DWORD n)
{
    WCHAR w[1024];
    int k;
    if (m && m != SELF) return GetModuleFileNameA(m, out, n);
    if (!ot_uwp_GetModuleFileNameW(NULL, w, 1024) || !n) return 0;
    k = WideCharToMultiByte(CP_ACP, 0, w, -1, out, (int)n, NULL, NULL);
    if (k <= 0) { out[n - 1] = 0; return n; }
    return (DWORD)(k - 1);
}
HRSRC   WINAPI ot_uwp_FindResourceA(HMODULE m, LPCSTR name, LPCSTR type) { return FindResourceA(m ? m : SELF, name, type); }
HGLOBAL WINAPI ot_uwp_LoadResource(HMODULE m, HRSRC r) { return LoadResource(m ? m : SELF, r); }
DWORD   WINAPI ot_uwp_SizeofResource(HMODULE m, HRSRC r) { return SizeofResource(m ? m : SELF, r); }

/* Started by the shell: "--play", the launcher's PLAY (the player's settings.ini). */
LPWSTR WINAPI ot_uwp_GetCommandLineW(void) { static WCHAR c[] = L"\"SSX Tricky.exe\" --play"; return c; }
LPSTR  WINAPI ot_uwp_GetCommandLineA(void) { static char c[] = "\"SSX Tricky.exe\" --play"; return c; }
LPWSTR *WINAPI ot_uwp_CommandLineToArgvW(LPCWSTR cmd, int *n)
{
    static const WCHAR a0[] = L"SSX Tricky.exe", a1[] = L"--play";
    size_t bytes = 3 * sizeof(LPWSTR) + sizeof a0 + sizeof a1;
    LPWSTR *v = (LPWSTR *)LocalAlloc(LMEM_FIXED, bytes);
    (void)cmd;
    if (!v) return NULL;
    v[0] = (LPWSTR)(v + 3);
    v[1] = (LPWSTR)((char *)(v + 3) + sizeof a0);
    v[2] = NULL;
    memcpy(v[0], a0, sizeof a0);
    memcpy(v[1], a1, sizeof a1);
    if (n) *n = 2;
    return v;
}

/* freopen("NUL"): a scratch file of the data folder instead (the callers put
 * another handle over the stream with _dup2 right after). */
FILE *ot_uwp_freopen(const char *path, const char *mode, FILE *stream)
{
    WCHAR w[MAX_PATH + 16], wm[8];
    size_t i;
    if (!path || _stricmp(path, "NUL") || !s_host || !s_host->data_dir) return freopen(path, mode, stream);
    _snwprintf(w, MAX_PATH + 16, L"%ls\\nul.tmp", s_host->data_dir);
    for (i = 0; i < 7 && mode[i]; i++) wm[i] = (WCHAR)mode[i];
    wm[i] = 0;
    return _wfreopen(w, wm, stream);
}

/* -- the window ---------------------------------------------------------- */

ATOM WINAPI RegisterClassExW(const WNDCLASSEXW *wc) { return 1; }
HWND WINAPI CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h,
                            HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) { return FAKE_HWND; }
LRESULT WINAPI DefWindowProcW(HWND h, UINT m, WPARAM w, LPARAM l) { return 0; }
BOOL WINAPI IsWindow(HWND h) { return h == FAKE_HWND; }
BOOL WINAPI IsWindowVisible(HWND h) { return h == FAKE_HWND && visible(); }
BOOL WINAPI IsIconic(HWND h) { return h == FAKE_HWND && !visible(); }
BOOL WINAPI IsZoomed(HWND h) { return FALSE; }
HWND WINAPI GetForegroundWindow(void) { return visible() ? FAKE_HWND : NULL; }
BOOL WINAPI SetForegroundWindow(HWND h) { return TRUE; }
HWND WINAPI GetTopWindow(HWND h) { return NULL; }
HWND WINAPI GetWindow(HWND h, UINT cmd) { return NULL; }
HWND WINAPI GetShellWindow(void) { return NULL; }
DWORD WINAPI GetWindowThreadProcessId(HWND h, LPDWORD pid)
{
    if (h != FAKE_HWND) return 0;
    if (pid) *pid = GetCurrentProcessId();
    return 1;       /* a thread that is never this one: the shell's */
}
HMENU WINAPI GetMenu(HWND h) { return NULL; }
BOOL WINAPI SetMenu(HWND h, HMENU m) { return TRUE; }
BOOL WINAPI GetClientRect(HWND h, LPRECT r)
{
    if (!r) return FALSE;
    r->left = r->top = 0;
    win_size(&r->right, &r->bottom);
    return TRUE;
}
BOOL WINAPI GetWindowRect(HWND h, LPRECT r) { return GetClientRect(h, r); }
BOOL WINAPI AdjustWindowRect(LPRECT r, DWORD style, BOOL menu) { return TRUE; }
BOOL WINAPI AdjustWindowRectEx(LPRECT r, DWORD style, BOOL menu, DWORD ex) { return TRUE; }
static LONG_PTR s_wlp[8];
static LONG_PTR *wlp_slot(int i) { return &s_wlp[(unsigned)(i + 32) / 8 % 8]; }
LONG_PTR WINAPI GetWindowLongPtrW(HWND h, int i) { return *wlp_slot(i); }
LONG_PTR WINAPI SetWindowLongPtrW(HWND h, int i, LONG_PTR v) { LONG_PTR o = *wlp_slot(i); *wlp_slot(i) = v; return o; }
BOOL WINAPI GetWindowPlacement(HWND h, WINDOWPLACEMENT *p)
{
    if (!p) return FALSE;
    memset(p, 0, sizeof *p);
    p->length = sizeof *p;
    p->showCmd = SW_SHOWMAXIMIZED;
    GetClientRect(h, &p->rcNormalPosition);
    return TRUE;
}
BOOL WINAPI SetWindowPlacement(HWND h, const WINDOWPLACEMENT *p) { return TRUE; }
BOOL WINAPI SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT f) { return TRUE; }
BOOL WINAPI ShowWindow(HWND h, int cmd) { return TRUE; }
BOOL WINAPI ShowWindowAsync(HWND h, int cmd) { return TRUE; }
BOOL WINAPI UpdateWindow(HWND h) { return TRUE; }
BOOL WINAPI SetWindowTextW(HWND h, LPCWSTR t) { return TRUE; }
int  WINAPI GetWindowTextW(HWND h, LPWSTR t, int n) { if (t && n > 0) t[0] = 0; return 0; }
UINT_PTR WINAPI SetTimer(HWND h, UINT_PTR id, UINT ms, TIMERPROC fn) { return id ? id : 1; }
HCURSOR WINAPI SetCursor(HCURSOR c) { return NULL; }
HCURSOR WINAPI LoadCursorW(HINSTANCE i, LPCWSTR n) { return NULL; }
HICON WINAPI LoadIconW(HINSTANCE i, LPCWSTR n) { return NULL; }
HGDIOBJ WINAPI GetStockObject(int i) { return NULL; }
BOOL WINAPI SetProcessDPIAware(void) { return TRUE; }
BOOL WINAPI ot_uwp_SystemParametersInfoW(UINT action, UINT n, PVOID p, UINT f) { return FALSE; }

/* Messages: none ever arrive. GetMessage keeps its thread (the PC build's
 * window thread) asleep until the app is closing, then says "quit". */
BOOL WINAPI PeekMessageA(LPMSG m, HWND h, UINT a, UINT b, UINT f) { return FALSE; }
BOOL WINAPI GetMessageW(LPMSG m, HWND h, UINT a, UINT b)
{
    while (!quitting()) Sleep(50);
    return 0;
}
BOOL WINAPI TranslateMessage(const MSG *m) { return FALSE; }
LRESULT WINAPI DispatchMessageA(const MSG *m) { return 0; }
LRESULT WINAPI DispatchMessageW(const MSG *m) { return 0; }
BOOL WINAPI PostMessageW(HWND h, UINT m, WPARAM w, LPARAM l) { return TRUE; }
void WINAPI PostQuitMessage(int code) { }

/* -- the display: one, the window's size, 60 Hz -------------------------- */

HMONITOR WINAPI MonitorFromPoint(POINT p, DWORD f) { return FAKE_MONITOR; }
HMONITOR WINAPI MonitorFromWindow(HWND h, DWORD f) { return FAKE_MONITOR; }
BOOL WINAPI ot_uwp_GetMonitorInfoW(HMONITOR m, LPMONITORINFO mi)
{
    if (!mi || mi->cbSize < sizeof(MONITORINFO)) return FALSE;
    mi->rcMonitor.left = mi->rcMonitor.top = 0;
    win_size(&mi->rcMonitor.right, &mi->rcMonitor.bottom);
    mi->rcWork = mi->rcMonitor;
    mi->dwFlags = MONITORINFOF_PRIMARY;
    if (mi->cbSize >= sizeof(MONITORINFOEXW))
        wcscpy(((MONITORINFOEXW *)mi)->szDevice, L"\\\\.\\DISPLAY1");
    return TRUE;
}
BOOL WINAPI EnumDisplaySettingsW(LPCWSTR dev, DWORD mode, DEVMODEW *dm)
{
    LONG w, h;
    if (!dm || (mode != ENUM_CURRENT_SETTINGS && mode != ENUM_REGISTRY_SETTINGS && mode != 0)) return FALSE;
    win_size(&w, &h);
    dm->dmSize = sizeof *dm;
    dm->dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
    dm->dmPelsWidth = (DWORD)w;
    dm->dmPelsHeight = (DWORD)h;
    dm->dmBitsPerPel = 32;
    dm->dmDisplayFrequency = 60;
    return TRUE;
}
LONG WINAPI ChangeDisplaySettingsExW(LPCWSTR dev, DEVMODEW *dm, HWND h, DWORD f, LPVOID p)
{
    return dm ? DISP_CHANGE_BADMODE : DISP_CHANGE_SUCCESSFUL;
}
BOOL WINAPI EnumDisplayDevicesA(LPCSTR dev, DWORD i, PDISPLAY_DEVICEA dd, DWORD f) { return FALSE; }
LONG WINAPI GetDisplayConfigBufferSizes(UINT32 f, UINT32 *paths, UINT32 *modes) { return ERROR_NOT_SUPPORTED; }
LONG WINAPI QueryDisplayConfig(UINT32 f, UINT32 *np, DISPLAYCONFIG_PATH_INFO *p, UINT32 *nm,
                               DISPLAYCONFIG_MODE_INFO *m, DISPLAYCONFIG_TOPOLOGY_ID *t) { return ERROR_NOT_SUPPORTED; }
LONG WINAPI DisplayConfigGetDeviceInfo(DISPLAYCONFIG_DEVICE_INFO_HEADER *h) { return ERROR_NOT_SUPPORTED; }

/* -- keyboard (the PC; the console has none) ----------------------------- */

SHORT WINAPI GetAsyncKeyState(int vk)
{
    return (s_host && s_host->key_down && s_host->key_down(vk)) ? (SHORT)0x8000 : 0;
}
SHORT WINAPI GetKeyState(int vk) { return GetAsyncKeyState(vk); }
UINT WINAPI MapVirtualKeyW(UINT code, UINT type) { return 0; }

/* -- messages for the player --------------------------------------------- */

int WINAPI MessageBoxW(HWND h, LPCWSTR text, LPCWSTR title, UINT type)
{
    fprintf(stderr, "[message] %ls: %ls\n", title ? title : L"", text ? text : L"");
    fflush(stderr);
    if (s_host && s_host->message) s_host->message(title, text);
    return IDOK;
}
int WINAPI MessageBoxA(HWND h, LPCSTR text, LPCSTR title, UINT type)
{
    WCHAR wt[256], wx[2048];
    MultiByteToWideChar(CP_ACP, 0, title ? title : "", -1, wt, 256); wt[255] = 0;
    MultiByteToWideChar(CP_ACP, 0, text ? text : "", -1, wx, 2048);  wx[2047] = 0;
    return MessageBoxW(h, wx, wt, type);
}

/* -- folders and the shell ----------------------------------------------- */

/* Every "known folder" is the app's own data folder: the only one it may write. */
HRESULT WINAPI SHGetKnownFolderPath(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR *out)
{
    size_t n;
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!s_host || !s_host->data_dir) return E_FAIL;
    n = (wcslen(s_host->data_dir) + 1) * sizeof(WCHAR);
    *out = (PWSTR)CoTaskMemAlloc(n);
    if (!*out) return E_OUTOFMEMORY;
    memcpy(*out, s_host->data_dir, n);
    return S_OK;
}
HRESULT WINAPI SHGetFolderPathW(HWND h, int csidl, HANDLE token, DWORD flags, LPWSTR out)
{
    if (!out || !s_host || !s_host->data_dir || wcslen(s_host->data_dir) >= MAX_PATH) return E_FAIL;
    wcscpy(out, s_host->data_dir);
    return S_OK;
}
int WINAPI SHCreateDirectoryExW(HWND h, LPCWSTR path, const SECURITY_ATTRIBUTES *sa)
{
    WCHAR p[1024];
    size_t i, n;
    if (!path || (n = wcslen(path)) >= 1024) return ERROR_BAD_PATHNAME;
    memcpy(p, path, (n + 1) * sizeof(WCHAR));
    for (i = 3; i < n; i++) {
        if (p[i] == L'\\' || p[i] == L'/') {
            p[i] = 0;
            CreateDirectoryW(p, NULL);
            p[i] = L'\\';
        }
    }
    if (CreateDirectoryW(p, NULL)) return ERROR_SUCCESS;
    return (int)GetLastError();
}
HINSTANCE WINAPI ShellExecuteW(HWND h, LPCWSTR op, LPCWSTR file, LPCWSTR args, LPCWSTR dir, INT show)
{
    return (HINSTANCE)(INT_PTR)5;   /* SE_ERR_ACCESSDENIED */
}
BOOL WINAPI GetUserNameW(LPWSTR out, LPDWORD n)
{
    static const WCHAR name[] = L"Player";
    if (!n || !out || *n < sizeof name / sizeof name[0]) { if (n) *n = sizeof name / sizeof name[0]; return FALSE; }
    memcpy(out, name, sizeof name);
    *n = sizeof name / sizeof name[0];
    return TRUE;
}
BOOL WINAPI GetUserNameA(LPSTR out, LPDWORD n)
{
    static const char name[] = "Player";
    if (!n || !out || *n < sizeof name) { if (n) *n = sizeof name; return FALSE; }
    memcpy(out, name, sizeof name);
    *n = sizeof name;
    return TRUE;
}
int WINAPIV wsprintfW(LPWSTR out, LPCWSTR fmt, ...)
{
    va_list ap;
    int k;
    va_start(ap, fmt);
    k = _vsnwprintf(out, 1024, fmt, ap);    /* wsprintf's own limit */
    va_end(ap);
    if (k < 0) { out[1023] = 0; k = 1023; }
    return k;
}

/* -- the rest ------------------------------------------------------------- */

BOOL WINAPI K32EnumProcessModules(HANDLE p, HMODULE *mods, DWORD cb, LPDWORD needed)
{
    /* The game's own module alone: what the sampling profiler (XBOX_PROFILE)
     * resolves addresses in. */
    (void)p;
    if (needed) *needed = sizeof(HMODULE);
    if (!mods || cb < sizeof(HMODULE)) return FALSE;
    mods[0] = ot_uwp_GetModuleHandleA(NULL);
    return TRUE;
}
/* NtPulseEvent: the waiters there are now are released, the event ends unset. */
BOOL WINAPI PulseEvent(HANDLE e)
{
    BOOL ok = SetEvent(e);
    Sleep(0);
    ResetEvent(e);
    return ok;
}
/* waveOut is the audio fallback when XAudio2 is missing; XAudio2 is always there. */
MMRESULT WINAPI waveOutOpen(LPHWAVEOUT h, UINT id, LPCWAVEFORMATEX f, DWORD_PTR cb, DWORD_PTR inst, DWORD flags) { return MMSYSERR_NODRIVER; }
MMRESULT WINAPI waveOutClose(HWAVEOUT h) { return MMSYSERR_NODRIVER; }
MMRESULT WINAPI waveOutPrepareHeader(HWAVEOUT h, LPWAVEHDR hdr, UINT n) { return MMSYSERR_NODRIVER; }
MMRESULT WINAPI waveOutUnprepareHeader(HWAVEOUT h, LPWAVEHDR hdr, UINT n) { return MMSYSERR_NODRIVER; }
MMRESULT WINAPI waveOutWrite(HWAVEOUT h, LPWAVEHDR hdr, UINT n) { return MMSYSERR_NODRIVER; }
MMRESULT WINAPI waveOutReset(HWAVEOUT h) { return MMSYSERR_NODRIVER; }

/* -- XInput, found at run time --------------------------------------------
 * Not imported by name: a DLL the system lacks would keep the whole game
 * from loading. The console's own (xinputuap.dll) first, then the PC's. */
typedef DWORD (WINAPI *XiGetState)(DWORD, XINPUT_STATE *);
typedef DWORD (WINAPI *XiSetState)(DWORD, XINPUT_VIBRATION *);
typedef DWORD (WINAPI *XiGetCaps)(DWORD, DWORD, XINPUT_CAPABILITIES *);
static XiGetState s_xi_get;
static XiSetState s_xi_set;
static XiGetCaps  s_xi_caps;
static volatile LONG s_xi_state;    /* 0 = not looked for, 1 = looking, 2 = done */

static void xi_load(void)
{
    static const WCHAR *const names[] = { L"xinputuap.dll", L"xinput1_4.dll", L"xinput9_1_0.dll" };
    size_t i;
    if (s_xi_state == 2) return;
    if (InterlockedCompareExchange(&s_xi_state, 1, 0) != 0) {
        while (s_xi_state != 2) Sleep(0);
        return;
    }
    for (i = 0; i < sizeof names / sizeof names[0] && !s_xi_get; i++) {
        HMODULE m = LoadLibraryExW(names[i], NULL, 0);
        if (!m) continue;
        s_xi_get  = (XiGetState)(void *)GetProcAddress(m, "XInputGetState");
        s_xi_set  = (XiSetState)(void *)GetProcAddress(m, "XInputSetState");
        s_xi_caps = (XiGetCaps)(void *)GetProcAddress(m, "XInputGetCapabilities");
        fprintf(stderr, "UWP: XInput from %ls%s\n", names[i], s_xi_get ? "" : " (no XInputGetState)");
    }
    if (!s_xi_get) fprintf(stderr, "UWP: no XInput library found\n");
    InterlockedExchange(&s_xi_state, 2);
}
DWORD WINAPI XInputGetState(DWORD i, XINPUT_STATE *st)
{
    xi_load();
    return s_xi_get ? s_xi_get(i, st) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI XInputSetState(DWORD i, XINPUT_VIBRATION *v)
{
    xi_load();
    return s_xi_set ? s_xi_set(i, v) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI XInputGetCapabilities(DWORD i, DWORD f, XINPUT_CAPABILITIES *c)
{
    xi_load();
    return s_xi_caps ? s_xi_caps(i, f, c) : ERROR_DEVICE_NOT_CONNECTED;
}

/* ---- text conversion with the system code pages: Latin-1, everywhere ---- */
#undef WideCharToMultiByte
#undef MultiByteToWideChar

static void conv_note(void)
{
    static int told;
    WCHAR w[4] = { 'A', 'b', '9', 0 };
    char a[8] = { 0 };
    int n;
    if (told) return;
    told = 1;
    SetLastError(0);
    n = WideCharToMultiByte(CP_ACP, 0, w, -1, a, sizeof a, NULL, NULL);
    fprintf(stderr, "[UWP] system code page: ACP %u, OEMCP %u; a CP_ACP conversion of \"Ab9\" by the system gives %d bytes \"%s\" (error %lu); "
            "the game's are done as Latin-1\n", GetACP(), GetOEMCP(), n, a, GetLastError());
}

int WINAPI ot_uwp_WideCharToMultiByte(UINT cp, DWORD flags, LPCWCH w, int nw, LPSTR out, int nout, LPCCH def, LPBOOL used)
{
    int i, n;
    if (cp != CP_ACP && cp != CP_OEMCP && cp != CP_THREAD_ACP)
        return WideCharToMultiByte(cp, flags, w, nw, out, nout, def, used);
    conv_note();
    if (used) *used = FALSE;
    if (!w || nw == 0) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (nw < 0) { for (n = 0; w[n]; n++) ; n++; } else n = nw;
    if (nout == 0) return n;
    if (!out || nout < n) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    for (i = 0; i < n; i++) {
        if (w[i] < 0x100) out[i] = (char)w[i];
        else { out[i] = def ? *def : '?'; if (used) *used = TRUE; }
    }
    return n;
}

int WINAPI ot_uwp_MultiByteToWideChar(UINT cp, DWORD flags, LPCCH s, int ns, LPWSTR out, int nout)
{
    int i, n;
    if (cp != CP_ACP && cp != CP_OEMCP && cp != CP_THREAD_ACP)
        return MultiByteToWideChar(cp, flags, s, ns, out, nout);
    conv_note();
    if (!s || ns == 0) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (ns < 0) { for (n = 0; s[n]; n++) ; n++; } else n = ns;
    if (nout == 0) return n;
    if (!out || nout < n) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    for (i = 0; i < n; i++) out[i] = (WCHAR)(unsigned char)s[i];
    return n;
}

/* ---- the path a handle was opened with ---- */
#undef CreateFileW
#undef GetFinalPathNameByHandleW
#define HP_N 512
static struct { HANDLE h; WCHAR path[MAX_PATH]; } g_hp[HP_N];
static SRWLOCK g_hp_lock = SRWLOCK_INIT;

HANDLE WINAPI ot_uwp_CreateFileW(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl)
{
    HANDLE h = CreateFileW(path, access, share, sa, disp, flags, tmpl);
    if (h != INVALID_HANDLE_VALUE && h && path) {
        int i, slot = -1;
        size_t len = wcslen(path);
        AcquireSRWLockExclusive(&g_hp_lock);
        for (i = 0; i < HP_N; i++) {
            if (g_hp[i].h == h) { slot = i; break; }        /* the value was handed out again */
            if (slot < 0 && !g_hp[i].h) slot = i;
        }
        if (slot < 0) { static unsigned next; slot = (int)(next++ % HP_N); }
        g_hp[slot].h = h;
        if (len >= MAX_PATH) g_hp[slot].path[0] = 0;
        else {
            memcpy(g_hp[slot].path, path, (len + 1) * sizeof(WCHAR));
            while (len > 3 && g_hp[slot].path[len - 1] == L'\\') g_hp[slot].path[--len] = 0;   /* as the system gives it */
        }
        ReleaseSRWLockExclusive(&g_hp_lock);
    }
    return h;
}

DWORD WINAPI ot_uwp_GetFinalPathNameByHandleW(HANDLE h, LPWSTR out, DWORD n, DWORD flags)
{
    WCHAR mine[MAX_PATH];
    DWORD len = 0, sys;
    int i;
    static int told;
    AcquireSRWLockShared(&g_hp_lock);
    for (i = 0; i < HP_N; i++)
        if (g_hp[i].h == h) { len = (DWORD)wcslen(g_hp[i].path); memcpy(mine, g_hp[i].path, (len + 1) * sizeof(WCHAR)); break; }
    ReleaseSRWLockShared(&g_hp_lock);
    if (!told) {
        WCHAR real[MAX_PATH];
        told = 1;
        SetLastError(0);
        sys = GetFinalPathNameByHandleW(h, real, MAX_PATH, flags);
        fprintf(stderr, "[UWP] path of a handle: the system gives %lu chars (error %lu) \"%ls\"; opened as \"%ls\"\n",
                (unsigned long)sys, GetLastError(), sys && sys < MAX_PATH ? real : L"", len ? mine : L"(not ours)");
    }
    if (!len) return GetFinalPathNameByHandleW(h, out, n, flags);
    if (len + 4 >= n) return len + 5;
    memcpy(out, L"\\\\?\\", 4 * sizeof(WCHAR));
    memcpy(out + 4, mine, (len + 1) * sizeof(WCHAR));
    return len + 4;
}
