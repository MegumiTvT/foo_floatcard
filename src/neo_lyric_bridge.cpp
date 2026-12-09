#include "neo_lyric_bridge.h"
#include "neo_lyric_guids.h"
#include "card_lyrics_policy.h"

namespace fc::neo_lyrics {
namespace {

DesktopLyricsOwnership g_desktopOwnership;

bool same_guid(const GUID& a, const GUID& b) noexcept {
    return memcmp(&a, &b, sizeof(GUID)) == 0;
}

bool find_command_on_main_thread(const GUID& wanted, bool* checked = nullptr) noexcept {
    if (checked) *checked = false;
    try {
        for (auto entry : mainmenu_commands::enumerate()) {
            try {
                const t_uint32 count = entry->get_command_count();
                for (t_uint32 i = 0; i < count; ++i) {
                    if (!same_guid(entry->get_command(i), wanted)) continue;
                    if (checked) {
                        pfc::string8 label;
                        t_uint32 flags = 0;
                        entry->get_display(i, label, flags);
                        *checked = (flags & mainmenu_commands::flag_checked) != 0;
                    }
                    return true;
                }
            } catch (...) {
                // Ignore a component whose menu service disappeared during enumeration.
            }
        }
    } catch (...) {
        // NeoESLyric is optional. Missing services and shutdown races are no-ops.
    }
    return false;
}

bool execute_on_main_thread(const GUID& wanted) noexcept {
    try {
        if (!find_command_on_main_thread(wanted)) return false;
        return mainmenu_commands::g_execute(wanted);
    } catch (...) {
        return false;
    }
}

bool desktop_open_on_main_thread(bool& opened) noexcept {
    return find_command_on_main_thread(kDesktopStatusGuid, &opened);
}

} // namespace

void ensure_fullscreen() {
    try {
        fb2k::inMainThread([] {
            (void)execute_on_main_thread(kFullscreenGuid);
        });
    } catch (...) {
        // Keep cover input independent from optional lyric component availability.
    }
}

void before_play_on_main_thread() {
    bool wasOpen = false;
    const bool haveBeforeState = desktop_open_on_main_thread(wasOpen);
    const bool haveEnsureCommand = find_command_on_main_thread(kEnsureDesktopOpenGuid);
    if (haveEnsureCommand) (void)execute_on_main_thread(kEnsureDesktopOpenGuid);
    bool isOpen = false;
    const bool haveAfterState = desktop_open_on_main_thread(isOpen);
    g_desktopOwnership.afterPlay(haveBeforeState && haveAfterState, wasOpen, isOpen);
}

void before_pause_on_main_thread() {
    (void)g_desktopOwnership.beforePause();
    (void)execute_on_main_thread(kEnsureDesktopClosedGuid);
}

} // namespace fc::neo_lyrics
