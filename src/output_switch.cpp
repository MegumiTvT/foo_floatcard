#include "output_switch.h"
#include "fc_log.h"

#include <SDK/output.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace fc {
namespace {

struct Device {
    std::wstring name;
    GUID output = {};
    GUID device = {};
    bool available = true;
};

struct Snapshot {
    std::vector<Device> devices;
    int current = -1;
    bool valid = false;
};

struct MenuPayload {
    Snapshot snapshot;
    RECT anchor{};
};

bool same_guid(const GUID& a, const GUID& b) noexcept {
    return memcmp(&a, &b, sizeof(GUID)) == 0;
}

bool same_device(const Device& a, const Device& b) noexcept {
    return same_guid(a.output, b.output) && same_guid(a.device, b.device);
}

class DeviceCollector : public output_device_list_callback {
public:
    std::vector<Device>* devices = nullptr;

    void onDevice(const char* fullName, const GUID& output, const GUID& device) override {
        if (!devices) return;
        Device item;
        item.name = fc::widen(fullName ? fullName : "");
        item.output = output;
        item.device = device;
        devices->push_back(std::move(item));
    }
};

// Main-thread-only cache retains names for devices that disappear while the menu
// is open or between two menu invocations; stale entries are shown disabled.
std::vector<Device> g_knownDevices;
bool g_started = false;
bool g_watchInstalled = false;

Snapshot take_snapshot_on_main_thread() {
    Snapshot snapshot;
    auto manager = output_manager_v2::tryGet();
    if (!manager.is_valid()) return snapshot;

    outputCoreConfig_t config = {};
    try {
        manager->getCoreConfig(&config, sizeof(config));
        DeviceCollector collector;
        collector.devices = &snapshot.devices;
        manager->listDevices(collector);
    } catch (...) {
        return snapshot;
    }
    snapshot.valid = true;

    for (const Device& live : snapshot.devices) {
        auto known = std::find_if(g_knownDevices.begin(), g_knownDevices.end(),
            [&](const Device& item) { return same_device(item, live); });
        if (known == g_knownDevices.end()) g_knownDevices.push_back(live);
        else {
            known->name = live.name;
            known->available = true;
        }
    }
    for (const Device& known : g_knownDevices) {
        const bool alreadyListed = std::any_of(snapshot.devices.begin(), snapshot.devices.end(),
            [&](const Device& item) { return same_device(item, known); });
        if (!alreadyListed) {
            Device unavailable = known;
            unavailable.available = false;
            snapshot.devices.push_back(std::move(unavailable));
        }
    }
    for (size_t i = 0; i < snapshot.devices.size(); ++i) {
        if (same_guid(snapshot.devices[i].output, config.m_output) &&
            same_guid(snapshot.devices[i].device, config.m_device)) {
            snapshot.current = static_cast<int>(i);
            break;
        }
    }
    return snapshot;
}

void select_device_on_main_thread(const Device& chosen) {
    try {
        auto manager = output_manager_v2::tryGet();
        if (!manager.is_valid()) return;
        Snapshot latest = take_snapshot_on_main_thread();
        const bool stillAvailable = std::any_of(latest.devices.begin(), latest.devices.end(),
            [&](const Device& item) { return item.available && same_device(item, chosen); });
        if (!stillAvailable) {
            fc::logf("[output] selected device disappeared; switch skipped");
            return;
        }
        if (latest.current >= 0 && same_device(latest.devices[latest.current], chosen)) return;

        manager->setCoreConfigDevice(chosen.output, chosen.device);
        const Snapshot confirmed = take_snapshot_on_main_thread();
        const bool selected = confirmed.current >= 0 &&
            same_device(confirmed.devices[confirmed.current], chosen);
        const bool available = selected && confirmed.devices[confirmed.current].available;
        fc::logf("[output] switch %s", available ? "confirmed" : "readback mismatch");
    } catch (...) {
        fc::logf("[output] device switch failed");
    }
}

void select_device(const Device& chosen) {
    try {
        fb2k::inMainThread([chosen] { select_device_on_main_thread(chosen); });
    } catch (...) {
        fc::logf("[output] could not schedule device switch");
    }
}

void show_native_menu(HWND owner, const MenuPayload& payload) {
    const Snapshot& snapshot = payload.snapshot;
    HMENU menu = ::CreatePopupMenu();
    if (!menu) return;

    if (!snapshot.valid || snapshot.devices.empty()) {
        ::AppendMenuW(menu, MF_STRING | MF_GRAYED, 1, L"没有可用的输出设备");
    } else {
        for (size_t i = 0; i < snapshot.devices.size(); ++i) {
            const Device& device = snapshot.devices[i];
            UINT flags = MF_STRING;
            if (!device.available) flags |= MF_GRAYED;
            ::AppendMenuW(menu, flags, static_cast<UINT_PTR>(i + 1), device.name.c_str());
        }
        if (snapshot.current >= 0 && snapshot.current < static_cast<int>(snapshot.devices.size())) {
            ::CheckMenuRadioItem(menu, 1, static_cast<UINT>(snapshot.devices.size()),
                static_cast<UINT>(snapshot.current + 1), MF_BYCOMMAND);
        }
    }

    RECT work{};
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    HMONITOR monitor = ::MonitorFromRect(&payload.anchor, MONITOR_DEFAULTTONEAREST);
    const bool haveWorkArea = ::GetMonitorInfoW(monitor, &info) != FALSE;
    if (haveWorkArea) work = info.rcWork;
    const int itemCount = snapshot.valid && !snapshot.devices.empty()
        ? static_cast<int>(snapshot.devices.size()) : 1;
    int menuHeight = itemCount * ::GetSystemMetrics(SM_CYMENU) + 2;
    int menuWidth = ::GetSystemMetrics(SM_CXMENUCHECK) + 36;
    if (snapshot.valid) {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        HDC dc = ::GetDC(owner);
        HFONT menuFont = nullptr;
        HGDIOBJ previousFont = nullptr;
        if (dc && ::SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0)) {
            menuFont = ::CreateFontIndirectW(&metrics.lfMenuFont);
            if (menuFont) previousFont = ::SelectObject(dc, menuFont);
        }
        for (const Device& device : snapshot.devices) {
            SIZE extent{};
            if (dc && ::GetTextExtentPoint32W(dc, device.name.c_str(),
                    static_cast<int>(device.name.size()), &extent)) {
                const int textWidth = static_cast<int>(extent.cx) + ::GetSystemMetrics(SM_CXMENUCHECK) + 36;
                menuWidth = (std::max)(menuWidth, textWidth);
            }
        }
        if (previousFont) ::SelectObject(dc, previousFont);
        if (menuFont) ::DeleteObject(menuFont);
        if (dc) ::ReleaseDC(owner, dc);
    }
    int x = payload.anchor.right;
    int y = payload.anchor.top;
    if (haveWorkArea) {
        const int workLeft = static_cast<int>(work.left);
        const int workTop = static_cast<int>(work.top);
        const int workRight = static_cast<int>(work.right);
        const int workBottom = static_cast<int>(work.bottom);
        const int workWidth = workRight - workLeft;
        const int workHeight = workBottom - workTop;
        if (menuWidth > workWidth) menuWidth = workWidth;
        if (menuHeight > workHeight) menuHeight = workHeight;
        x = (std::max)(workLeft + menuWidth, (std::min)(x, workRight));
        y = (std::max)(workTop + menuHeight, (std::min)(y, workBottom));
    }

    ::SetForegroundWindow(owner);
    const UINT picked = static_cast<UINT>(::TrackPopupMenu(menu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_RIGHTALIGN,
        x, y, 0, owner, nullptr));
    ::DestroyMenu(menu);
    ::PostMessageW(owner, WM_NULL, 0, 0);
    if (picked == 0 || !snapshot.valid || picked > snapshot.devices.size()) return;
    const Device& device = snapshot.devices[picked - 1];
    if (device.available) select_device(device);
}

class ConfigWatcher : public output_config_change_callback {
public:
    void outputConfigChanged() override {
        try {
            fb2k::inMainThread([] { (void)take_snapshot_on_main_thread(); });
        } catch (...) {
        }
    }
};
ConfigWatcher g_configWatcher;

} // namespace

void out_switch_start() {
    if (g_started) return;
    g_started = true;
    try {
        fb2k::inMainThread([] {
            (void)take_snapshot_on_main_thread();
            auto manager = output_manager_v2::tryGet();
            if (!manager.is_valid()) return;
            try {
                manager->addCallback(&g_configWatcher);
                g_watchInstalled = true;
            } catch (...) {
            }
        });
    } catch (...) {
        g_started = false;
    }
}

void out_switch_stop() {
    if (!g_started) return;
    g_started = false;
    try {
        fb2k::inMainThread([] {
            if (!g_watchInstalled) return;
            auto manager = output_manager_v2::tryGet();
            if (manager.is_valid()) {
                try { manager->removeCallback(&g_configWatcher); } catch (...) {}
            }
            g_watchInstalled = false;
        });
    } catch (...) {
        g_watchInstalled = false;
    }
}

void out_switch_request_menu(HWND owner, const RECT& buttonAnchor) {
    if (!owner || !::IsWindow(owner)) return;
    try {
        fb2k::inMainThread([owner, buttonAnchor] {
            auto* payload = new (std::nothrow) MenuPayload();
            if (!payload) return;
            payload->snapshot = take_snapshot_on_main_thread();
            payload->anchor = buttonAnchor;
            if (!::PostMessageW(owner, WM_FC_OUTPUT_MENU_READY, 0,
                    reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        });
    } catch (...) {
    }
}

bool out_switch_handle_menu_message(HWND owner, UINT message, LPARAM payloadValue) {
    if (message != WM_FC_OUTPUT_MENU_READY) return false;
    std::unique_ptr<MenuPayload> payload(reinterpret_cast<MenuPayload*>(payloadValue));
    if (payload && owner && ::IsWindow(owner)) show_native_menu(owner, *payload);
    return true;
}

} // namespace fc
