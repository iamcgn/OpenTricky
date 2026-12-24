/* SPDX-License-Identifier: GPL-3.0-only */
/* OpenTricky for Xbox One (developer mode): what the UWP shell calls.
 *
 * There is no launcher on the console. This does the little of its work the
 * game cannot start without: it finds the disc image in the app's data
 * folder (LocalState), writes a first settings.ini suited to a TV, and
 * then runs the PC build's own WinMain as its launcher's PLAY does. */
#include <windows.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <wchar.h>
#include "uwp_host.h"
#include "launcher.h"

#ifdef OT_PGO_GEN
extern void __llvm_profile_set_filename(const char *name);
extern int __llvm_profile_write_file(void);
DWORD WINAPI ot_pgo_dump_thread(void *arg)
{
    const char *e;
    Sleep(5000);                        /* env.txt has been read by then */
    e = getenv("XBOX_PGO_DUMP");
    Sleep((DWORD)((e ? atoi(e) : 110) - 5) * 1000u);
    __llvm_profile_set_filename((const char *)arg);
    fprintf(stderr, "[PGO] profile written to %s: %d\n", (const char *)arg, __llvm_profile_write_file());
    fflush(stderr);
    return 0;
}
#endif

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int);

static int has_ext(const WCHAR *name, const WCHAR *ext)
{
    size_t n = wcslen(name), e = wcslen(ext);
    return n > e && _wcsicmp(name + n - e, ext) == 0;
}

/* The first good disc image of the data folder: its file name (the game
 * resolves a relative DiscImage from that folder). */
static BOOL find_disc(const WCHAR *dir, char *name, size_t name_sz, char *why, size_t why_sz)
{
    WCHAR pat[MAX_PATH + 8];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    BOOL found = FALSE;
    int seen = 0;

    _snwprintf(pat, MAX_PATH + 8, L"%ls\\*", dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    do {
        char full[MAX_PATH * 2], one[MAX_PATH];
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!has_ext(fd.cFileName, L".iso") && !has_ext(fd.cFileName, L".xiso")) continue;
        if (!WideCharToMultiByte(CP_ACP, 0, fd.cFileName, -1, one, sizeof one, NULL, NULL)) continue;
        seen++;
        snprintf(full, sizeof full, "%ls\\%s", dir, one);
        if (launcher_check_iso(full, why, why_sz)) {
            snprintf(name, name_sz, "%s", one);
            found = TRUE;
        }
    } while (!found && FindNextFileW(h, &fd));
    FindClose(h);
    if (!found && !seen) snprintf(why, why_sz, "No disc image (.iso) was found.");
    return found;
}

__declspec(dllexport) int ot_uwp_run(const OtUwpHost *host)
{
    static LauncherConfig cfg;
    char ini[MAX_PATH], resolved[MAX_PATH * 2], why[512] = "", name[MAX_PATH];
    WCHAR log[MAX_PATH + 32];
    BOOL first;

    if (!host || host->size < sizeof *host || !host->data_dir) return 2;
    ot_uwp_host_set(host);

    /* A UWP process has no console and no standard handles: everything the
     * game prints goes to a file in the data folder until its own log opens. */
    _snwprintf(log, MAX_PATH + 32, L"%ls\\startup.log", host->data_dir);
    _wfreopen(log, L"w", stdout);
    _wfreopen(log, L"a", stderr);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    printf("OpenTricky UWP: data folder %ls\n", host->data_dir);

#ifdef OT_PGO_GEN
    {   /* Profile-guided optimisation, recording build (PC only): the counters
         * are written to LocalState\ot.profraw after XBOX_PGO_DUMP seconds. */
        static char prof_path[MAX_PATH * 3];
        extern DWORD WINAPI ot_pgo_dump_thread(void *arg);
        WideCharToMultiByte(CP_ACP, 0, host->data_dir, -1, prof_path, sizeof prof_path - 16, NULL, NULL);
        strcat(prof_path, "\\ot.profraw");
        CloseHandle(CreateThread(NULL, 0, ot_pgo_dump_thread, prof_path, 0, NULL));
    }
#endif
    {   /* Diagnostics without a command line: each NAME=VALUE line of env.txt
         * in the data folder becomes an environment variable (XBOX_PERF=1 ...). */
        WCHAR envp[MAX_PATH + 16];
        FILE *ef;
        _snwprintf(envp, MAX_PATH + 16, L"%ls\\env.txt", host->data_dir);
        ef = _wfopen(envp, L"r");
        if (ef) {
            char line[512];
            while (fgets(line, sizeof line, ef)) {
                line[strcspn(line, "\r\n")] = 0;
                if (line[0] && line[0] != '#' && strchr(line, '=')) {
                    _putenv(line);
                    printf("env.txt: %s\n", line);
                }
            }
            fclose(ef);
        }
    }

    launcher_config_path(ini, sizeof ini);
    first = GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES;
    launcher_config_load(&cfg);

    launcher_resolve_path(cfg.iso, resolved, sizeof resolved);
    if (!cfg.iso[0] || !launcher_check_iso(resolved, why, sizeof why)) {
        /* Second place: a "disc" folder inside the package (package.py --disc),
         * for a console whose developer storage has no room for the image. */
        WCHAR in_pkg[MAX_PATH];
        BOOL packaged = FALSE;
        if (!find_disc(host->data_dir, name, sizeof name, why, sizeof why) && host->install_dir) {
            char one[MAX_PATH];
            /* ... or an "OpenTrickyDisc" folder beside the package's own (the
             * console's development volume, which outlives an update). */
            static const WCHAR *const where[] = { L"%ls\\disc", L"%ls\\..\\OpenTrickyDisc" };
            int k;
            for (k = 0; k < 2 && !packaged; k++) {
                _snwprintf(in_pkg, MAX_PATH, where[k], host->install_dir);
                in_pkg[MAX_PATH - 1] = 0;
                why[0] = 0;
                if (find_disc(in_pkg, one, sizeof one, why, sizeof why)) {
                    snprintf(name, sizeof name, "%ls\\%s", in_pkg, one);
                    packaged = TRUE;
                }
                printf("disc image in %ls: %s (error %lu)\n", in_pkg, packaged ? "found" : why, GetLastError());
            }
        }
        if (!packaged && !find_disc(host->data_dir, name, sizeof name, why, sizeof why)) {
            WCHAR msg[2048];
            _snwprintf(msg, 2048,
                L"%hs\n\nCopy the disc image of your own SSX Tricky (Xbox, USA) into this app's "
                L"LocalState folder, then start OpenTricky again:\n\n%ls\n\n"
                L"On the console: Xbox Device Portal > File explorer > LocalAppData > OpenTricky > LocalState.",
                why, host->data_dir);
            msg[2047] = 0;
            printf("no disc image: %s\n", why);
            if (host->message) host->message(L"OpenTricky", msg);
            return 3;
        }
        snprintf(cfg.iso, sizeof cfg.iso, "%s", name);
        first = TRUE;       /* save it below */
    }

    if (first) {
        unsigned w = 1920, h = 1080;
        if (GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES) {
            /* The first start: the whole TV, 16:9, the game's own 60 Hz. */
            host->window_size(&w, &h);
            cfg.width = (int)w;
            cfg.height = (int)h;
            cfg.aspect = LAUNCHER_ASPECT_169;
            cfg.fullscreen = 1;
            cfg.log_file = 1;
        }
        if (!launcher_config_save(&cfg)) printf("settings.ini could not be written\n");
    }
    fflush(stdout);
    return WinMain(NULL, NULL, (LPSTR)"", 0);
}
