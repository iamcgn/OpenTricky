/* SPDX-License-Identifier: GPL-3.0-only */
/* OpenTricky for Xbox One (developer mode): what the UWP shell (port/uwp/shell,
 * C++/WinRT, built with MSVC) hands the game DLL (built with llvm-mingw).
 * Plain C, no C++ or CRT object crosses the boundary. */
#ifndef OT_UWP_HOST_H
#define OT_UWP_HOST_H
#ifdef __cplusplus
extern "C" {
#endif

typedef struct OtUwpHost {
    unsigned size;                  /* sizeof(OtUwpHost) */
    void *core_window;              /* IUnknown* of the CoreWindow (the swap chain's target) */
    const wchar_t *data_dir;        /* ApplicationData LocalFolder: settings.ini, hdd\, logs, the disc image */
    const wchar_t *install_dir;     /* the package's folder (read-only) */
    /* The window's size in pixels, now (it changes on the PC, never on the console). */
    void (*window_size)(unsigned *w, unsigned *h);
    /* 1 once the shell has been asked to close or suspend for good. */
    int  (*quit_requested)(void);
    /* A message for the player (the game has no MessageBox here); blocks until dismissed. */
    void (*message)(const wchar_t *title, const wchar_t *text);
    /* Keyboard state by virtual key (the PC only), 0 or 1. */
    int  (*key_down)(int vk);
    /* Runs fn(arg) on the window's thread and waits for it (the swap chain is made there). */
    void (*run_on_ui)(void (*fn)(void *), void *arg);
    /* 0 while the window is hidden (another app in front on the console). */
    int  (*visible)(void);
} OtUwpHost;

void ot_uwp_host_set(const OtUwpHost *host);
const OtUwpHost *ot_uwp_host(void);

#ifdef __cplusplus
}
#endif
#endif
