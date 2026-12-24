// SPDX-License-Identifier: GPL-3.0-only
// OpenTricky for Xbox One (developer mode): the UWP shell.
//
// A UWP app has no HWND and no WinMain of its own making: it is handed a
// CoreWindow on its main thread and must keep that thread dispatching. This
// small C++/WinRT program does exactly that and nothing of the game: it owns
// the CoreWindow, loads the game (ssx_tricky.dll, built with llvm-mingw) and
// runs it on a thread of its own, as the PC build runs it beside its window
// thread. What the game needs from the window goes through OtUwpHost
// (../uwp_host.h), plain C.
#include <windows.h>
#include <atomic>
#include <string>
#include <thread>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Popups.h>
#include <winrt/Windows.UI.ViewManagement.h>

#include "../uwp_host.h"

using namespace winrt;
using namespace winrt::Windows::ApplicationModel;
using namespace winrt::Windows::ApplicationModel::Core;
using namespace winrt::Windows::ApplicationModel::Activation;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Graphics::Display;
using namespace winrt::Windows::Storage;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::UI::Popups;
using namespace winrt::Windows::UI::ViewManagement;

namespace {

std::atomic<unsigned> g_w{1920}, g_h{1080};
std::atomic<int>      g_quit{0};
std::atomic<int>      g_visible{1};
std::atomic<unsigned char> g_keys[256];
CoreDispatcher        g_dispatcher{nullptr};
std::wstring          g_data_dir, g_install_dir;

void host_window_size(unsigned *w, unsigned *h)
{
    if (w) *w = g_w.load();
    if (h) *h = g_h.load();
}

int host_quit_requested(void) { return g_quit.load(); }
int host_visible(void)        { return g_visible.load(); }

int host_key_down(int vk)
{
    return (vk >= 0 && vk < 256) ? g_keys[vk].load() : 0;
}

// Runs fn(arg) on the window's thread and waits for it. The swap chain of a
// CoreWindow is made there.
void host_run_on_ui(void (*fn)(void *), void *arg)
{
    if (!g_dispatcher || g_dispatcher.HasThreadAccess()) { fn(arg); return; }
    HANDLE done = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
    g_dispatcher.RunAsync(CoreDispatcherPriority::High, [=]() {
        fn(arg);
        SetEvent(done);
    });
    WaitForSingleObjectEx(done, INFINITE, FALSE);
    CloseHandle(done);
}

void host_message(const wchar_t *title, const wchar_t *text)
{
    std::wstring t = title ? title : L"OpenTricky", m = text ? text : L"";
    if (!g_dispatcher) return;
    HANDLE done = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
    g_dispatcher.RunAsync(CoreDispatcherPriority::Normal, [=]() {
        try {
            MessageDialog dlg(m, t);
            auto op = dlg.ShowAsync();
            op.Completed([=](auto const &, auto const &) { SetEvent(done); });
        } catch (...) {
            SetEvent(done);
        }
    });
    WaitForSingleObjectEx(done, INFINITE, FALSE);
    CloseHandle(done);
}

void update_size(CoreWindow const &window)
{
    Rect b = window.Bounds();
    double k = 1.0;
    try { k = DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel(); } catch (...) {}
    unsigned w = (unsigned)(b.Width * k + 0.5), h = (unsigned)(b.Height * k + 0.5);
    if (w >= 16 && h >= 16) { g_w = w; g_h = h; }
}

typedef int (*OtUwpRun)(const OtUwpHost *);

void game_thread(void *core_window_abi)
{
    static OtUwpHost host;
    int rc = 1;
    host.size           = sizeof host;
    host.core_window    = core_window_abi;
    host.data_dir       = g_data_dir.c_str();
    host.install_dir    = g_install_dir.c_str();
    host.window_size    = host_window_size;
    host.quit_requested = host_quit_requested;
    host.message        = host_message;
    host.key_down       = host_key_down;
    host.run_on_ui      = host_run_on_ui;
    host.visible        = host_visible;

    HMODULE m = LoadPackagedLibrary(L"ssx_tricky.dll", 0);
    if (!m) {
        wchar_t msg[160];
        swprintf_s(msg, L"ssx_tricky.dll could not be loaded (error %lu).", GetLastError());
        host_message(L"OpenTricky", msg);
    } else {
        OtUwpRun run = (OtUwpRun)GetProcAddress(m, "ot_uwp_run");
        if (run) rc = run(&host);
        else host_message(L"OpenTricky", L"ssx_tricky.dll has no ot_uwp_run.");
    }
    (void)rc;
    CoreApplication::Exit();
}

struct App : implements<App, IFrameworkViewSource, IFrameworkView>
{
    CoreWindow m_window{nullptr};

    IFrameworkView CreateView() { return *this; }

    void Initialize(CoreApplicationView const &view)
    {
        view.Activated([](CoreApplicationView const &, IActivatedEventArgs const &) {
            CoreWindow::GetForCurrentThread().Activate();
        });
        // Nothing to save that the game does not save itself; let go at once.
        CoreApplication::Suspending([](IInspectable const &, SuspendingEventArgs const &e) {
            e.SuspendingOperation().GetDeferral().Complete();
        });
    }

    void SetWindow(CoreWindow const &window)
    {
        m_window = window;
        g_dispatcher = window.Dispatcher();

        // The console: the whole screen, no "TV safe area" border.
        try {
            ApplicationView::GetForCurrentView().SetDesiredBoundsMode(ApplicationViewBoundsMode::UseCoreWindow);
        } catch (...) {}
        // B on the console is "back", which would leave the app: it is the game's.
        try {
            SystemNavigationManager::GetForCurrentView().BackRequested(
                [](IInspectable const &, BackRequestedEventArgs const &e) { e.Handled(true); });
        } catch (...) {}

        window.Closed([](CoreWindow const &, CoreWindowEventArgs const &) { g_quit = 1; });
        window.SizeChanged([](CoreWindow const &w, WindowSizeChangedEventArgs const &) { update_size(w); });
        window.VisibilityChanged([](CoreWindow const &, VisibilityChangedEventArgs const &e) {
            g_visible = e.Visible() ? 1 : 0;
        });
        window.KeyDown([](CoreWindow const &, KeyEventArgs const &e) {
            unsigned vk = (unsigned)e.VirtualKey();
            if (vk < 256) g_keys[vk] = 1;
        });
        window.KeyUp([](CoreWindow const &, KeyEventArgs const &e) {
            unsigned vk = (unsigned)e.VirtualKey();
            if (vk < 256) g_keys[vk] = 0;
        });
        update_size(window);
    }

    void Load(hstring const &) {}

    void Run()
    {
        m_window.Activate();
        update_size(m_window);
        g_data_dir    = ApplicationData::Current().LocalFolder().Path().c_str();
        g_install_dir = Package::Current().InstalledLocation().Path().c_str();

        // The game keeps the window alive through its ABI pointer for as long as it runs.
        void *abi = winrt::get_abi(m_window);
        std::thread(game_thread, abi).detach();

        m_window.Dispatcher().ProcessEvents(CoreProcessEventsOption::ProcessUntilQuit);
    }

    void Uninitialize() {}
};

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    winrt::init_apartment();
    CoreApplication::Run(make<App>());
    return 0;
}
