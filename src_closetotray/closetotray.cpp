// foo_closetotray - keep foobar2000 living in the system tray.
//
//   * Closing the main window hides it to the tray instead of exiting, no
//     matter how the close was requested (title-bar X, Alt+F4, taskbar menu).
//   * Launching foobar2000 with /hide (which the Run-key autostart uses) starts
//     it with no main window on screen: only the tray icon is left.
//
// The component owns no tray icon of its own: the Default User Interface
// already puts one there, and clicking it restores the window, because a hidden
// window is exactly the state the interface itself creates when it hides to the
// tray.
//
// Implementation note: the main window's window procedure belongs to the
// interface, which re-installs its own procedure whenever it reconfigures the
// frame and does not chain back, so subclassing the window is pointless. Close
// requests, however, always travel through the queue of the interface thread
// (mouse and keyboard input, and even the taskbar's "close window" command are
// posted), so a WH_GETMESSAGE hook sees them before the interface does and can
// swallow them.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <strsafe.h>

#include <SDK/foobar2000.h>
#include <SDK/filesystem.h>
#include <SDK/initquit.h>
#include <SDK/menu.h>

DECLARE_COMPONENT_VERSION("Close to Tray", "1.0.0",
    "Keeps foobar2000 in the system tray.\n"
    "Closing the main window hides it instead of exiting, and starting foobar2000 "
    "with /hide leaves only the tray icon on screen (no window, no taskbar button).");

VALIDATE_COMPONENT_FILENAME("foo_closetotray.dll");

namespace {

HWND g_main = nullptr;
HHOOK g_msgHook = nullptr;

// ---------------------------------------------------------------- logging ---

HANDLE g_logHandle = INVALID_HANDLE_VALUE;

void log_close() {
    if (g_logHandle != INVALID_HANDLE_VALUE) {
        ::CloseHandle(g_logHandle);
        g_logHandle = INVALID_HANDLE_VALUE;
    }
}

void logf(const char* fmt, ...) {
    if (g_logHandle == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    char buf[1024];
    int head = _snprintf_s(buf, sizeof(buf), _TRUNCATE, "[%02u:%02u:%02u.%03u] ",
                           st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    if (head < 0) return;
    va_list args;
    va_start(args, fmt);
    _vsnprintf_s(buf + head, sizeof(buf) - (size_t)head, _TRUNCATE, fmt, args);
    va_end(args);
    size_t len = strlen(buf);
    if (len + 2 >= sizeof(buf)) len = sizeof(buf) - 3;
    buf[len++] = '\r';
    buf[len++] = '\n';
    DWORD written = 0;
    ::WriteFile(g_logHandle, buf, (DWORD)len, &written, nullptr);
    ::FlushFileBuffers(g_logHandle);
}

void log_open() {
    wchar_t path[MAX_PATH * 2]{};
    try {
        pfc::string8 native;
        if (filesystem::g_get_native_path(core_api::get_profile_path(), native) && native.length() > 0) {
            pfc::stringcvt::string_wide_from_utf8 wide(native.c_str());
            ::StringCchCopyW(path, ARRAYSIZE(path), wide.get_ptr());
        }
    } catch (...) {
    }
    if (!path[0]) {
        ::GetTempPathW(ARRAYSIZE(path), path);
    }
    size_t len = wcslen(path);
    while (len > 0 && (path[len - 1] == L'\\' || path[len - 1] == L'/')) path[--len] = 0;
    ::StringCchCatW(path, ARRAYSIZE(path), L"\\closetotray.log");
    g_logHandle = ::CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// ------------------------------------------------------------ window logic ---

bool window_shown() {
    return g_main && ::IsWindowVisible(g_main) && !::IsIconic(g_main);
}

void hide_to_tray(const char* why) {
    if (!g_main) return;
    if (!::IsWindowVisible(g_main)) return; // already in the tray
    ::ShowWindow(g_main, SW_HIDE);
    logf("hide via %s -> vis=%d iconic=%d", why,
         ::IsWindowVisible(g_main) ? 1 : 0, ::IsIconic(g_main) ? 1 : 0);
}

void show_window(const char* why) {
    if (!g_main) return;
    ::ShowWindow(g_main, SW_SHOW);
    ::ShowWindow(g_main, SW_RESTORE);
    ::SetForegroundWindow(g_main);
    logf("show via %s -> vis=%d iconic=%d", why,
         ::IsWindowVisible(g_main) ? 1 : 0, ::IsIconic(g_main) ? 1 : 0);
}

bool is_close_request(const MSG& msg) {
    if (msg.message == WM_CLOSE) return true;
    if (msg.message == WM_SYSCOMMAND && (msg.wParam & 0xFFF0) == SC_CLOSE) return true;
    if ((msg.message == WM_NCLBUTTONDOWN || msg.message == WM_NCLBUTTONDBLCLK) &&
        (msg.wParam & 0xFFFF) == HTCLOSE) {
        return true; // a real click on the title bar's close button
    }
    return false;
}

LRESULT CALLBACK get_message_hook(int code, WPARAM wParam, LPARAM lParam) {
    if (code >= 0 && g_main) {
        MSG* msg = reinterpret_cast<MSG*>(lParam);
        if (msg && msg->hwnd == g_main && is_close_request(*msg)) {
            char why[64];
            _snprintf_s(why, sizeof(why), _TRUNCATE, "close request 0x%04X", msg->message);
            hide_to_tray(why);
            msg->message = WM_NULL;
            msg->wParam = 0;
            msg->lParam = 0;
        }
    }
    return ::CallNextHookEx(nullptr, code, wParam, lParam);
}

// -------------------------------------------------------------- cmdline ---

// Token scan: true when the command line contains /hide or -hide.
bool cmdline_has_hide() {
    const wchar_t* cl = ::GetCommandLineW();
    if (!cl) return false;
    size_t len = wcslen(cl);
    wchar_t token[64];
    size_t ti = 0;
    bool inQuote = false;
    for (size_t i = 0; i <= len; ++i) {
        wchar_t c = (i < len) ? cl[i] : L' ';
        if (c == L'"') {
            inQuote = !inQuote;
            continue;
        }
        if (!inQuote && (c == L' ' || c == L'\t')) {
            if (ti > 0) {
                token[ti] = 0;
                ti = 0;
                if ((_wcsicmp(token, L"/hide") == 0) || (_wcsicmp(token, L"-hide") == 0)) {
                    return true;
                }
            }
        } else if (ti + 1 < ARRAYSIZE(token)) {
            token[ti++] = c;
        }
    }
    return false;
}

// ---------------------------------------------------------------- initquit ---

class closetotray_init : public initquit {
public:
    void on_init() override {
        log_open();
        logf("---- foo_closetotray 1.0.0 start ----");
        g_main = fb2k::get_main_window();
        if (!g_main) {
            logf("main window not available at on_init; nothing to do");
            return;
        }
        logf("main window hwnd=%p vis=%d iconic=%d", (void*)g_main,
             ::IsWindowVisible(g_main) ? 1 : 0, ::IsIconic(g_main) ? 1 : 0);

        DWORD uiThread = ::GetWindowThreadProcessId(g_main, nullptr);
        g_msgHook = ::SetWindowsHookExW(WH_GETMESSAGE, &get_message_hook, nullptr, uiThread);
        logf("message hook installed=%d (thread %lu)", g_msgHook ? 1 : 0, uiThread);

        if (cmdline_has_hide()) {
            logf("/hide present -> hiding at startup");
            hide_to_tray("startup /hide");
        }
    }

    void on_quit() override {
        if (g_msgHook) {
            ::UnhookWindowsHookEx(g_msgHook);
            g_msgHook = nullptr;
            logf("message hook removed");
        }
        logf("---- quit ----");
        log_close();
    }
};

initquit_factory_t<closetotray_init> g_initquit;

// ------------------------------------------------------------ menu ------

class closetotray_menu : public mainmenu_commands {
public:
    t_uint32 get_command_count() override { return 2; }

    GUID get_command(t_uint32 index) override {
        if (index == 0) return g_toggle;
        return g_status;
    }

    void get_name(t_uint32 index, pfc::string_base& out) override {
        if (index == 0) {
            out = "关闭到托盘: 显示/隐藏主窗口";
        } else {
            out = "关闭到托盘: 记录当前窗口状态";
        }
    }

    bool get_description(t_uint32 index, pfc::string_base& out) override {
        out = (index == 0) ? "切换主窗口显示状态（隐藏时只留托盘图标）"
                           : "把主窗口的可见状态写进 closetotray.log";
        return true;
    }

    GUID get_parent() override { return mainmenu_groups::view; }

    void execute(t_uint32 index, ctx_t /*ctx*/) override {
        if (index == 0) {
            if (window_shown()) {
                hide_to_tray("menu toggle");
            } else {
                show_window("menu toggle");
            }
        } else {
            logf("status: vis=%d iconic=%d", ::IsWindowVisible(g_main) ? 1 : 0,
                 ::IsIconic(g_main) ? 1 : 0);
        }
    }

private:
    static const GUID g_toggle;
    static const GUID g_status;
};

const GUID closetotray_menu::g_toggle = {0x2f5c1d84, 0x90ab, 0x4c11, {0x8e, 0x21, 0x6d, 0x14, 0x77, 0x3a, 0xb9, 0x52}};
const GUID closetotray_menu::g_status = {0x7b3e6a19, 0x15c4, 0x4f8d, {0x9a, 0x60, 0x2c, 0x58, 0xd1, 0x04, 0x6e, 0x83}};

mainmenu_commands_factory_t<closetotray_menu> g_menu;

} // namespace
