#include "stdafx.h"
#include "card_core.h"
#include "fc_log.h"
#include <commctrl.h>

// Plain Win32 preferences page: no ATL/WTL on this machine.
namespace {

const GUID g_prefsGuid =
    {0x5f2a91c4, 0x7d63, 0x4a18, {0x8e, 0x25, 0x3b, 0x94, 0xd0, 0x61, 0xa7, 0x0c}};

const UINT ID_DELAY_LABEL = 1001;
const UINT ID_DELAY_EDIT = 1002;
const UINT ID_DIM_LABEL = 1003;
const UINT ID_DIM_EDIT = 1004;
const UINT ID_HINT = 1005;
const UINT ID_DOCK_CHECK = 1006;
const UINT ID_DOCK_LABEL = 1007;
const UINT ID_DOCK_COMBO = 1008;

void set_font(HWND ctrl) {
    ::SendMessageW(ctrl, WM_SETFONT, (WPARAM)::GetStockObject(DEFAULT_GUI_FONT), TRUE);
}

class card_prefs;

LRESULT CALLBACK prefs_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref);

class card_prefs : public preferences_page_instance {
public:
    card_prefs(HWND parent, preferences_page_callback::ptr callback) : m_callback(callback) {
        m_wnd = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
            0, 0, 440, 244, parent, nullptr, nullptr, nullptr);
        if (!m_wnd) {
            fc::logf("[prefs] window creation failed");
            return;
        }
        m_label_delay = ::CreateWindowExW(0, L"STATIC", L"停留多久后淡出（毫秒）",
            WS_CHILD | WS_VISIBLE, 0, 10, 260, 20, m_wnd, (HMENU)(INT_PTR)ID_DELAY_LABEL, nullptr, nullptr);
        m_edit_delay = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_NUMBER | ES_AUTOHSCROLL, 270, 8, 100, 24, m_wnd,
            (HMENU)(INT_PTR)ID_DELAY_EDIT, nullptr, nullptr);
        m_label_dim = ::CreateWindowExW(0, L"STATIC", L"淡出后的不透明度（10-100 %）",
            WS_CHILD | WS_VISIBLE, 0, 48, 260, 20, m_wnd, (HMENU)(INT_PTR)ID_DIM_LABEL, nullptr, nullptr);
        m_edit_dim = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_NUMBER | ES_AUTOHSCROLL, 270, 46, 100, 24, m_wnd,
            (HMENU)(INT_PTR)ID_DIM_EDIT, nullptr, nullptr);
        m_hint = ::CreateWindowExW(0, L"STATIC",
            L"卡片的透明度只影响绘制，不会隐藏窗口；拖动卡片主体可移动，拖动边缘可缩放。",
            WS_CHILD | WS_VISIBLE, 0, 90, 420, 22, m_wnd, (HMENU)(INT_PTR)ID_HINT, nullptr, nullptr);

        m_dock_check = ::CreateWindowExW(0, L"BUTTON", L"没有音乐播放时，把卡片收进屏幕边缘（只留封面）",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 118, 420, 24, m_wnd,
            (HMENU)(INT_PTR)ID_DOCK_CHECK, nullptr, nullptr);
        m_dock_label = ::CreateWindowExW(0, L"STATIC", L"收纳到哪一侧（暂停播放时保持展开）",
            WS_CHILD | WS_VISIBLE, 0, 152, 260, 20, m_wnd, (HMENU)(INT_PTR)ID_DOCK_LABEL,
            nullptr, nullptr);
        m_dock_combo = ::CreateWindowExW(0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWNLIST, 270, 148, 150, 120, m_wnd,
            (HMENU)(INT_PTR)ID_DOCK_COMBO, nullptr, nullptr);
        if (m_dock_combo) {
            ::SendMessageW(m_dock_combo, CB_ADDSTRING, 0, (LPARAM)L"右侧边缘");
            ::SendMessageW(m_dock_combo, CB_ADDSTRING, 0, (LPARAM)L"左侧边缘");
            ::SendMessageW(m_dock_combo, CB_ADDSTRING, 0, (LPARAM)L"跟随最近的一侧");
        }
        m_dock_hint = ::CreateWindowExW(0, L"STATIC",
            L"收纳后屏幕上只保留完整的专辑封面；鼠标移到封面上会自动展开，离开后按上面的延迟重新收回。",
            WS_CHILD | WS_VISIBLE, 0, 182, 420, 46, m_wnd, nullptr, nullptr, nullptr);

        for (HWND h : {m_label_delay, m_edit_delay, m_label_dim, m_edit_dim, m_hint,
                 m_dock_check, m_dock_label, m_dock_combo, m_dock_hint}) {
            if (h) set_font(h);
        }
        load_from_config();
        m_dirty = false;
        // Edits are children of m_wnd, so their notifications arrive there.
        ::SetWindowSubclass(m_wnd, prefs_proc, 1, (DWORD_PTR)this);
    }

    ~card_prefs() {
        if (m_wnd) ::DestroyWindow(m_wnd);
    }

    HWND get_wnd() override { return m_wnd; }

    t_uint32 get_state() override {
        t_uint32 state = preferences_state::resettable;
        if (m_dirty) state |= preferences_state::changed;
        return state;
    }

    void apply() override {
        const int delay = read_int(m_edit_delay, 2500, 0, 600000);
        const int dim = read_int(m_edit_dim, 30, 10, 100);
        fc::core_set_fade_delay_ms(delay);
        fc::core_set_dim_percent(dim);
        fc::core_set_dock_enabled(is_checked(m_dock_check));
        fc::core_set_dock_side(read_combo(m_dock_combo, 0));
        load_from_config();
        m_dirty = false;
        if (m_callback.is_valid()) m_callback->on_state_changed();
        fc::logf("[prefs] applied delay=%d dim=%d dock=%d side=%d", delay, dim,
            (int)fc::core_dock_enabled(), fc::core_dock_side());
    }

    void reset() override {
        fc::core_set_fade_delay_ms(2500);
        fc::core_set_dim_percent(30);
        fc::core_set_dock_enabled(true);
        fc::core_set_dock_side(0);
        load_from_config();
        m_dirty = false;
        if (m_callback.is_valid()) m_callback->on_state_changed();
    }

private:
    void load_from_config() {
        wchar_t buf[32];
        swprintf_s(buf, L"%d", fc::core_fade_delay_ms());
        ::SetWindowTextW(m_edit_delay, buf);
        swprintf_s(buf, L"%d", fc::core_dim_percent());
        ::SetWindowTextW(m_edit_dim, buf);
        if (m_dock_check) {
            ::SendMessageW(m_dock_check, BM_SETCHECK,
                fc::core_dock_enabled() ? BST_CHECKED : BST_UNCHECKED, 0);
        }
        if (m_dock_combo) {
            int side = fc::core_dock_side();
            if (side < 0 || side > 2) side = 0;
            ::SendMessageW(m_dock_combo, CB_SETCURSEL, (WPARAM)side, 0);
        }
        update_dock_controls();
    }

    // The side choice is meaningless while auto-docking is off.
    void update_dock_controls() {
        const bool on = is_checked(m_dock_check);
        if (m_dock_combo) ::EnableWindow(m_dock_combo, on ? TRUE : FALSE);
        if (m_dock_label) ::EnableWindow(m_dock_label, on ? TRUE : FALSE);
    }

    static bool is_checked(HWND check) {
        return check && ::SendMessageW(check, BM_GETCHECK, 0, 0) == BST_CHECKED;
    }

    static int read_combo(HWND combo, int fallback) {
        if (!combo) return fallback;
        LRESULT sel = ::SendMessageW(combo, CB_GETCURSEL, 0, 0);
        if (sel == CB_ERR) return fallback;
        return (int)sel;
    }

    static int read_int(HWND edit, int fallback, int lo, int hi) {
        wchar_t buf[32]{};
        ::GetWindowTextW(edit, buf, 32);
        int v = _wtoi(buf);
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        (void)fallback;
        return v;
    }

    void mark_dirty() {
        if (!m_dirty) {
            m_dirty = true;
            if (m_callback.is_valid()) m_callback->on_state_changed();
        }
    }

    HWND m_wnd = nullptr;
    HWND m_label_delay = nullptr;
    HWND m_edit_delay = nullptr;
    HWND m_label_dim = nullptr;
    HWND m_edit_dim = nullptr;
    HWND m_hint = nullptr;
    HWND m_dock_check = nullptr;
    HWND m_dock_label = nullptr;
    HWND m_dock_combo = nullptr;
    HWND m_dock_hint = nullptr;
    bool m_dirty = false;
    preferences_page_callback::ptr m_callback;

public:
    LRESULT handle(HWND, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg != WM_COMMAND) return 0;
        const UINT code = HIWORD(wp);
        if (code == EN_CHANGE || code == BN_CLICKED || code == CBN_SELCHANGE) {
            if ((HWND)lp == m_dock_check) update_dock_controls();
            mark_dirty();
            return 0;
        }
        return 0;
    }
};

// The parent page window must forward WM_COMMAND from its child edits.
LRESULT CALLBACK prefs_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
    DWORD_PTR ref) {
    auto* self = reinterpret_cast<card_prefs*>(ref);
    if (msg == WM_COMMAND && self) return self->handle(hwnd, msg, wp, lp);
    return ::DefSubclassProc(hwnd, msg, wp, lp);
}

class card_prefs_page : public preferences_page_v3 {
public:
    const char* get_name() override { return "悬浮音乐卡片"; }

    GUID get_guid() override { return g_prefsGuid; }

    GUID get_parent_guid() override { return preferences_page::guid_tools; }

    preferences_page_instance::ptr instantiate(HWND parent, preferences_page_callback::ptr cb) override {
        return new service_impl_t<card_prefs>(parent, cb);
    }
};

preferences_page_factory_t<card_prefs_page> g_prefs_factory;

} // namespace

namespace fc {

void open_prefs_page() {
    ui_control::get()->show_preferences(g_prefsGuid);
}

} // namespace fc