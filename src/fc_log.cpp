#include "stdafx.h"
#include "fc_log.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>

namespace fc {

namespace {

std::mutex g_logMutex;
std::wstring g_logPath;
bool g_logReady = false;

void write_line_locked(const char* text) {
    if (!g_logReady) return;
    SYSTEMTIME st{};
    ::GetLocalTime(&st);

    char head[64];
    _snprintf_s(head, sizeof(head), _TRUNCATE, "[%02u:%02u:%02u.%03u] ",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    std::string line;
    line.reserve(strlen(head) + strlen(text) + 4);
    line += head;
    line += text;
    line += "\r\n";

    HANDLE h = ::CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    ::WriteFile(h, line.data(), (DWORD)line.size(), &written, nullptr);
    ::CloseHandle(h);
}

std::wstring make_log_path() {
    std::wstring result;
    try {
        pfc::string8 url = core_api::get_profile_path();
        pfc::string8 native;
        if (filesystem::g_get_native_path(url.c_str(), native) && native.length() > 0) {
            pfc::stringcvt::string_wide_from_utf8 wide(native.c_str());
            result.assign(wide.get_ptr(), (size_t)wide.length());
        }
    } catch (...) {
        result.clear();
    }
    if (result.empty()) {
        wchar_t temp[MAX_PATH]{};
        if (::GetTempPathW(MAX_PATH, temp) > 0) result = temp;
    }
    while (!result.empty() && (result.back() == L'\\' || result.back() == L'/')) result.pop_back();
    result += L"\\floatcard.log";
    return result;
}

} // namespace

void log_init() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logPath = make_log_path();
    g_logReady = true;

    // Truncate a stale log so each run is easy to read.
    HANDLE h = ::CreateFileW(g_logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) ::CloseHandle(h);

    write_line_locked("---- foo_floatcard log start ----");
    pfc::stringcvt::string_utf8_from_wide path(g_logPath.c_str());
    std::string msg = "log file: ";
    msg += path.get_ptr();
    write_line_locked(msg.c_str());
}

void logf(const char* fmt, ...) {
    char buffer[2048];
    va_list args;
    va_start(args, fmt);
    _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, fmt, args);
    va_end(args);
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        write_line_locked(buffer);
    }
    try { console::printf("foo_floatcard: %s", buffer); } catch (...) {}
}

void logw(const wchar_t* text) {
    if (!text) return;
    pfc::stringcvt::string_utf8_from_wide u8(text);
    logf("%s", u8.get_ptr());
}

std::wstring widen(const char* utf8) {
    if (!utf8 || !*utf8) return std::wstring();
    pfc::stringcvt::string_wide_from_utf8 w(utf8);
    return std::wstring(w.get_ptr(), (size_t)w.length());
}

std::string narrow(const wchar_t* wide) {
    if (!wide || !*wide) return std::string();
    pfc::stringcvt::string_utf8_from_wide u8(wide);
    return std::string(u8.get_ptr(), (size_t)u8.length());
}

} // namespace fc