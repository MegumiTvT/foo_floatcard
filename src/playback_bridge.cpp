#include "stdafx.h"
#include "playback_bridge.h"
#include "fc_log.h"
#include "neo_lyric_bridge.h"

namespace fc {
namespace {

CRITICAL_SECTION g_lock;
PlaybackSnapshot g_snap;
INIT_ONCE g_lock_once = INIT_ONCE_STATIC_INIT;

BOOL CALLBACK lock_init_once(PINIT_ONCE, PVOID, PVOID*) {
    ::InitializeCriticalSection(&g_lock);
    return TRUE;
}

void ensure_lock() {
    ::InitOnceExecuteOnce(&g_lock_once, lock_init_once, nullptr, nullptr);
}

// Main-thread only state.
metadb_handle_ptr g_handle;
titleformat_object::ptr g_tf_title;
titleformat_object::ptr g_tf_artist;
std::vector<uint8_t> g_cover;
uint32_t g_cover_stamp = 0;
std::wstring g_track_path;
std::wstring g_track_lyrics;
uint32_t g_lyric_stamp = 0;

// Bumped by the position probe so the UI can tell fresh data from stale.
volatile LONG g_pos_stamp = 0;

std::wstring widen_utf8(const pfc::string_base& s) {
    std::wstring out;
    const char* p = s.get_ptr();
    if (!p) return out;
    const int need = ::MultiByteToWideChar(CP_UTF8, 0, p, -1, nullptr, 0);
    if (need <= 1) return out;
    out.resize((size_t)need - 1);
    ::MultiByteToWideChar(CP_UTF8, 0, p, -1, &out[0], need);
    return out;
}

std::wstring path_file_stem(const std::wstring& path) {
    size_t slash = path.find_last_of(L"/\\");
    std::wstring name = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.erase(dot);
    return name;
}

std::wstring format_field(const metadb_handle_ptr& h, const titleformat_object::ptr& tf) {
    if (!h.is_valid() || tf.is_empty()) return std::wstring();
    pfc::string8 text;
    h->format_title(nullptr, text, tf, nullptr);
    if (text.is_empty()) {
        pfc::string8 url = h->get_path();
        pfc::string8 native;
        if (filesystem::g_get_native_path(url, native)) {
            return path_file_stem(widen_utf8(native));
        }
    }
    return widen_utf8(text);
}

void bump_locked() {
    ++g_snap.stamp;
}

void update_track_text_locked() {
    std::wstring title = format_field(g_handle, g_tf_title);
    std::wstring artist = format_field(g_handle, g_tf_artist);
    g_snap.title = title.empty() ? L"\u672A\u77E5\u6807\u9898" : title;   // 未知标题
    g_snap.artist = artist.empty() ? L"\u672A\u77E5\u827A\u672F\u5BB6" : artist;  // 未知艺术家
    g_snap.has_track = g_handle.is_valid();
    bump_locked();
}

void read_track_meta_locked() {
    if (!g_handle.is_valid()) return;

    // Native filesystem path: get_path() hands back a file:// URL.
    try {
        const char* url = g_handle->get_path();
        if (url && *url) {
            pfc::string8 native;
            if (filesystem::g_get_native_path(url, native)) {
                g_track_path = widen_utf8(native);
            }
        }
    } catch (...) {
        logf("[bridge] native path lookup threw");
    }

    // Embedded lyrics tag, if the file carries one.
    try {
        metadb_info_container::ptr info = g_handle->get_info_ref();
        if (info.is_valid()) {
            const file_info& fi = info->info();
            static const char* kLyricTags[] = {"UNSYNCEDLYRICS", "LYRICS", "LYRIC"};
            for (const char* tag : kLyricTags) {
                if (fi.meta_get_count_by_name(tag) == 0) continue;
                const char* value = fi.meta_get(tag, 0);
                if (value && *value) {
                    g_track_lyrics = widen_utf8(pfc::string8(value));
                    logf("[bridge] embedded lyrics tag=%s bytes=%u", tag, (unsigned)strlen(value));
                    break;
                }
            }
        }
    } catch (...) {
        logf("[bridge] lyric tag read threw");
    }
}

void read_cover_locked() {
    g_cover.clear();
    ++g_cover_stamp;
    g_track_path.clear();
    g_track_lyrics.clear();
    ++g_lyric_stamp;
    if (!g_handle.is_valid()) return;
    read_track_meta_locked();
    try {
        metadb_handle_list items;
        items.add_item(g_handle);
        album_art_extractor_instance_v2::ptr api =
            album_art_manager_v2::get()->open(items,
                pfc::list_single_ref_t<GUID>(album_art_ids::cover_front),
                fb2k::noAbort);
        album_art_data::ptr data;
        if (api.is_valid() && api->query(album_art_ids::cover_front, data, fb2k::noAbort)) {
            const t_size n = data->get_size();
            if (n > 0 && n < 32u * 1024u * 1024u) {
                g_cover.resize((size_t)n);
                memcpy(g_cover.data(), data->get_ptr(), (size_t)n);
                logf("[bridge] cover bytes=%u", (unsigned)n);
            }
        }
    } catch (...) {
        logf("[bridge] cover extraction threw");
    }
}

class position_probe : public main_thread_callback {
public:
    void callback_run() override {
        try {
            auto pc = playback_control::get();
            const double pos = pc->playback_get_position();
            const double len = pc->playback_get_length();
            ensure_lock();
    ::EnterCriticalSection(&g_lock);
            g_snap.position = pos > 0.0 ? pos : 0.0;
            g_snap.length = len > 0.0 ? len : 0.0;
            g_snap.playing = pc->is_playing();
            g_snap.paused = pc->is_paused();
            ::LeaveCriticalSection(&g_lock);
        } catch (...) {
            logf("[bridge] position probe threw");
        }
        ::InterlockedIncrement(&g_pos_stamp);
    }
};

class bridge_play_callback : public play_callback_static {
public:
    unsigned get_flags() override {
        return flag_on_playback_starting | flag_on_playback_new_track |
               flag_on_playback_stop | flag_on_playback_pause | flag_on_playback_seek |
               flag_on_playback_edited | flag_on_playback_dynamic_info |
               flag_on_playback_dynamic_info_track;
    }

    void on_playback_starting(play_control::t_track_command cmd, bool paused) override {
        const bool resume = (cmd == play_control::track_command_resume);
        if (!resume || true) {
            ensure_lock();
    ::EnterCriticalSection(&g_lock);
            g_snap.playing = true;
            g_snap.paused = paused;
            bump_locked();
            ::LeaveCriticalSection(&g_lock);
        }
    }

    void on_playback_new_track(metadb_handle_ptr track) override {
        g_handle = track;
        ensure_lock();
    ::EnterCriticalSection(&g_lock);
        update_track_text_locked();
        g_snap.playing = true;
        g_snap.paused = false;
        g_snap.position = 0.0;
        g_snap.length = 0.0;
        ::LeaveCriticalSection(&g_lock);
        read_cover_locked();
        ::InterlockedIncrement(&g_pos_stamp);
        logf("[bridge] new track: %ls - %ls", g_snap.title.c_str(), g_snap.artist.c_str());
    }

    void on_playback_stop(play_control::t_stop_reason reason) override {
        if (reason == play_control::stop_reason_starting_another) return;
        if (reason == play_control::stop_reason_shutting_down) return;
        ensure_lock();
    ::EnterCriticalSection(&g_lock);
        g_snap.playing = false;
        g_snap.paused = false;
        g_snap.position = 0.0;
        bump_locked();
        ::LeaveCriticalSection(&g_lock);
        logf("[bridge] stop reason=%d", (int)reason);
    }

    void on_playback_pause(bool state) override {
        ensure_lock();
    ::EnterCriticalSection(&g_lock);
        g_snap.paused = state;
        g_snap.playing = true;
        bump_locked();
        ::LeaveCriticalSection(&g_lock);
        logf("[bridge] pause=%d", (int)state);
    }

    void on_playback_seek(double time) override {
        ensure_lock();
    ::EnterCriticalSection(&g_lock);
        g_snap.position = time > 0.0 ? time : 0.0;
        bump_locked();
        ::LeaveCriticalSection(&g_lock);
    }

    void on_playback_edited(metadb_handle_ptr track) override {
        if (track == g_handle) {
            ensure_lock();
    ::EnterCriticalSection(&g_lock);
            update_track_text_locked();
            ::LeaveCriticalSection(&g_lock);
        }
    }

    void on_playback_dynamic_info(const file_info& info) override {
        ensure_lock();
    ::EnterCriticalSection(&g_lock);
        update_track_text_locked();
        ::LeaveCriticalSection(&g_lock);
    }

    void on_playback_dynamic_info_track(const file_info& info) override {
        ensure_lock();
    ::EnterCriticalSection(&g_lock);
        update_track_text_locked();
        ::LeaveCriticalSection(&g_lock);
    }

    void on_playback_time(double /*time*/) override {}

    void on_volume_change(float /*new_val*/) override {}
};

play_callback_static_factory_t<bridge_play_callback> g_cb_factory;

} // namespace

void bridge_init() {
    ensure_lock();
    try {
        titleformat_compiler::get()->compile_force(g_tf_title, "[%title%]");
        titleformat_compiler::get()->compile_force(g_tf_artist, "[%artist%]");
    } catch (...) {
        logf("[bridge] titleformat compile failed");
    }

    ensure_lock();
    ::EnterCriticalSection(&g_lock);
    g_snap = PlaybackSnapshot{};
    ::LeaveCriticalSection(&g_lock);

    try {
        auto pc = playback_control::get();
        pc->get_now_playing(g_handle);
        ensure_lock();
    ::EnterCriticalSection(&g_lock);
        update_track_text_locked();
        g_snap.playing = pc->is_playing();
        g_snap.paused = pc->is_paused();
        ::LeaveCriticalSection(&g_lock);
        if (g_handle.is_valid()) read_cover_locked();
    } catch (...) {
        logf("[bridge] initial snapshot failed");
    }
    logf("[bridge] init done");
}

void bridge_shutdown() {
    g_handle.release();
    // The critical section is intentionally left alive: play callbacks may
    // still arrive while foobar2000 is tearing services down.
}

void bridge_snapshot(PlaybackSnapshot& out) {
    ensure_lock();
    ensure_lock();
    ::EnterCriticalSection(&g_lock);
    out = g_snap;
    ::LeaveCriticalSection(&g_lock);
}

bool bridge_cover_bytes(std::vector<uint8_t>& out, uint32_t& stamp) {
    // An empty payload is a valid answer: the track simply has no art.
    if (g_cover_stamp == 0) return false;
    out = g_cover;
    stamp = g_cover_stamp;
    return true;
}

bool bridge_lyric_source(std::wstring& native_path, std::wstring& embedded, uint32_t& stamp) {
    if (g_lyric_stamp == 0) return false;
    // These strings are only mutated on the main thread while the card reads
    // them; a torn read would at worst show one stale line for 250 ms.
    native_path = g_track_path;
    embedded = g_track_lyrics;
    stamp = g_lyric_stamp;
    return !native_path.empty() || !embedded.empty();
}

void bridge_request_position() {
    ensure_lock();
    main_thread_callback::ptr cb = new service_impl_t<position_probe>();
    main_thread_callback_manager::get()->add_callback(cb);
}

void bridge_play_or_pause() {
    fb2k::inMainThread([] {
        try {
            auto pc = playback_control::get();
            const bool active = pc->is_playing();
            const bool paused = active && pc->is_paused();
            if (!active) {
                try { neo_lyrics::before_play_on_main_thread(); } catch (...) {}
                pc->start(playback_control::track_command_play, false);
            } else if (paused) {
                try { neo_lyrics::before_play_on_main_thread(); } catch (...) {}
                pc->pause(false);
            } else {
                try { neo_lyrics::before_pause_on_main_thread(); } catch (...) {}
                pc->pause(true);
            }
        } catch (...) {
            logf("[bridge] play/pause command failed");
        }
    });
}

void bridge_next() {
    fb2k::inMainThread([] { playback_control::get()->start(playback_control::track_command_next, false); });
}

void bridge_prev() {
    fb2k::inMainThread([] { playback_control::get()->start(playback_control::track_command_prev, false); });
}

void bridge_seek_fraction(double fraction) {
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    fb2k::inMainThread([fraction] {
        auto pc = playback_control::get();
        const double len = pc->playback_get_length();
        const bool active = pc->is_playing() || pc->is_paused();
        fc::logf("[bridge] seek request frac=%.3f len=%.1f active=%d", fraction, len, active ? 1 : 0);
        if (len > 0.0 && active) {
            pc->playback_seek(len * fraction);
            ::InterlockedIncrement(&g_pos_stamp);
        }
    });
}

uint32_t bridge_position_stamp() {
    return (uint32_t)::InterlockedCompareExchange(&g_pos_stamp, 0, 0);
}

} // namespace fc
