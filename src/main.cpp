#include "stdafx.h"
#include "card_core.h"
#include "playback_bridge.h"
#include "fc_log.h"
#include "output_switch.h"

DECLARE_COMPONENT_VERSION(
    "Floating Glass Card",
    "1.3.12",
    "A floating glass music card drawn on the desktop.\n"
    "Shows the current cover, title, artist, lyric line, time and progress of the playing track.\n"
    "Lyrics come from a sidecar .lrc file or an embedded UNSYNCEDLYRICS tag; enhanced LRC\n"
    "(<mm:ss.xx> word timings) is highlighted word by word.\n"
    "Drag the card to move it, drag an edge or corner to resize.\n"
        "Double-click the card to open its settings page.\n"
    "Pressing play can open NeoESLyric desktop lyrics with romanization; pausing closes only\n"
    "the desktop lyrics opened by this card. Clicking the album cover opens NeoESLyric fullscreen lyrics.\n"
    "The headphone button switches foobar2000's output device without changing the Windows default.\n"
    "When nothing is playing the card tucks itself into a screen edge and leaves only the album cover showing.\n"
    "Written for foobar2000 x64 2.25 or newer.\n");

VALIDATE_COMPONENT_FILENAME("foo_floatcard.dll");

FOOBAR2000_IMPLEMENT_CFG_VAR_DOWNGRADE;

namespace {

// {4b7e2f18-6a3d-4c55-9b8e-1f2a7c0d9e63}
const GUID g_guid_toggle = {0x4b7e2f18, 0x6a3d, 0x4c55, {0x9b, 0x8e, 0x1f, 0x2a, 0x7c, 0x0d, 0x9e, 0x63}};
// {9c1a5d42-7e08-4b3f-8a16-5d92e4b7c021}
const GUID g_guid_reset  = {0x9c1a5d42, 0x7e08, 0x4b3f, {0x8a, 0x16, 0x5d, 0x92, 0xe4, 0xb7, 0xc0, 0x21}};
// {7a41d3e9-2c58-4f61-950b-6d38a2c7145e}
const GUID g_guid_prefs  = {0x7a41d3e9, 0x2c58, 0x4f61, {0x95, 0x0b, 0x6d, 0x38, 0xa2, 0xc7, 0x14, 0x5e}};


class card_initquit : public initquit {
public:
    void on_init() override {
        fc::log_init();
        fc::bridge_init();
        try {
            fc::logf("[init] foobar2000 %s, target version %d",
                core_version_info::g_get_version_string(), (int)FOOBAR2000_TARGET_VERSION);
        } catch (...) {
            fc::logf("[init] version query failed");
        }
        fc::core_start();
        fc::out_switch_start();
    }

    void on_quit() override {
        fc::logf("[quit] shutting down");
        fc::out_switch_stop();
        fc::core_stop();
        fc::bridge_shutdown();
    }
};

initquit_factory_t<card_initquit> g_initquit;

class card_mainmenu : public mainmenu_commands {
public:
    t_uint32 get_command_count() override { return 3; }

    GUID get_command(t_uint32 index) override {
        if (index == 0) return g_guid_toggle;
        if (index == 1) return g_guid_reset;
        return g_guid_prefs;
    }

    void get_name(t_uint32 index, pfc::string_base& out) override {
        switch (index) {
        case 0: out = "桌面音乐卡片 - 显示 / 隐藏"; break;
        case 1: out = "桌面音乐卡片 - 重置位置与大小"; break;
        default: out = "桌面音乐卡片 - 设置…"; break;
        }
    }

    bool get_description(t_uint32 index, pfc::string_base& out) override {
        switch (index) {
        case 0: out = "显示或隐藏桌面悬浮音乐卡片"; break;
        case 1: out = "把卡片窗口移回屏幕右下角并恢复默认大小"; break;
        default: out = "打开卡片设置页面（淡出延迟与不透明度）"; break;
        }
        return true;
    }

    GUID get_parent() override { return mainmenu_groups::view; }

    void execute(t_uint32 index, ctx_t /*ctx*/) override {
        if (index == 0) {
            fc::core_toggle();
            fc::logf("[menu] toggle -> %s", fc::core_is_shown() ? "shown" : "hidden");
        } else if (index == 1) {
            fc::core_reset_layout();
            fc::logf("[menu] reset layout requested");
        } else {
            fc::open_prefs_page();
            fc::logf("[menu] open preferences requested");
        }
    }
};

mainmenu_commands_factory_t<card_mainmenu> g_mainmenu;

} // namespace
