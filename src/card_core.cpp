#include "stdafx.h"
#include "card_core.h"
#include "fc_log.h"
#include "render.h"
#include "playback_bridge.h"
#include "cover.h"
#include "lyrics.h"
#include "neo_lyric_bridge.h"
#include "output_switch.h"

namespace fc {

namespace {

const wchar_t* kClassName = L"foo_floatcard_window";
const UINT WM_FC_CMD = WM_APP + 11;   // wParam: 1 = show, 2 = hide, 3 = reset layout
const UINT kWatchdogTickMs = 400;
const UINT kFrameTickMs = 16;

// ---- persistent settings -----------------------------------------------
const GUID g_guidLayout =
    {0x6f1d2b7a, 0x3c58, 0x4a91, {0x9d, 0x24, 0x6b, 0x0e, 0x51, 0xa7, 0xd3, 0x18}};
const GUID g_guidShown =
    {0x1c93f0d6, 0x58b2, 0x47ee, {0xa1, 0x0f, 0x7d, 0x63, 0xc8, 0x2a, 0x94, 0x55}};

const GUID g_guidFade =
    {0x2d47c815, 0x6ae0, 0x4b39, {0x84, 0x57, 0x1c, 0xe2, 0x93, 0x0d, 0x6a, 0x71}};
const GUID g_guidDim =
    {0x9b3e5c02, 0x41d7, 0x4a86, {0xb2, 0x19, 0x57, 0x8f, 0x30, 0xc4, 0xe6, 0x2d}};

// Edge docking: 0 = dock, 1 = side preference (0 right, 1 left, 2 nearest edge).
const GUID g_guidDockOn =
    {0x4f8c1d36, 0x2a95, 0x4e70, {0xb3, 0x41, 0x8c, 0xd2, 0x16, 0x5f, 0xa9, 0x07}};
const GUID g_guidDockSide =
    {0xc58a7d19, 0x6b3e, 0x42d0, {0x94, 0x77, 0x2a, 0x0f, 0xd1, 0x83, 0x5c, 0x6e}};

cfg_struct_t<Layout> g_cfgLayout(g_guidLayout, Layout{});
cfg_bool g_cfgShown(g_guidShown, true);
cfg_int g_cfgFadeDelay(g_guidFade, 2500);   // idle ms before the card dims
cfg_int g_cfgDimPercent(g_guidDim, 30);     // dimmed opacity, percent
cfg_bool g_cfgDockOn(g_guidDockOn, true);   // tuck the card away when nothing plays
cfg_int g_cfgDockSide(g_guidDockSide, 0);   // 0 right edge, 1 left edge, 2 nearest

// ---- thread state -------------------------------------------------------
HANDLE g_thread = nullptr;
DWORD g_tid = 0;
HWND g_hwnd = nullptr;
HANDLE g_readyEvent = nullptr;
std::atomic<bool> g_desiredShown{true};

struct WatchState {
    bool visible = false;
    bool iconic = false;
    bool initialized = false;
};
WatchState g_watch;

// ---- interaction --------------------------------------------------------
bool g_tracking_leave = false;
bool g_hover = false;
DWORD g_last_mouse = 0;
float g_hover_t = 0.0f;
DWORD g_hold_lit_until = 0;   // keep the card fully lit just after it slides back in
float g_opacity = 1.0f;      // eased 0..1

// ---- edge docking ------------------------------------------------------
// Nothing playing -> fade out, slide behind the screen edge, leave only the
// cover visible. Hovering the cover or starting playback brings it back.
enum DockState { DS_FULL = 0, DS_FADE_OUT, DS_SLIDE_OUT, DS_FADE_DOCKED, DS_HIDDEN, DS_SLIDE_IN, DS_FADE_IN };
DockState g_dock = DS_FULL;
float g_dock_t = 0.0f;        // 0 = expanded, 1 = fully docked
float g_dock_fade = 1.0f;     // 1 = opaque, 0 = faded out
float g_dock_off = 0.0f;      // scene offset in DIP, handed to the renderer
RECT g_rest_rect{};           // window rect while expanded
bool g_rest_valid = false;
int g_dock_x = 0, g_dock_y = 0;
float g_dock_off_full = 0.0f;
int g_dock_side_now = 0;
bool g_dock_pending = false;
DWORD g_dock_ready_at = 0;
int g_hot_button = -1;
bool g_hot_bar = false;
bool g_hot_cover = false;      // pointer sits on the album art
bool g_cover_pressed = false;  // left button went down on the album art
float g_cover_press_x = 0.0f;  // press point in DIP, so a click can be told from a drag
float g_cover_press_y = 0.0f;
int g_pressed_button = -1;
bool g_seeking = false;
bool g_drag_armed = false;
float g_seek_preview = 0.0f;

// ---- rendering ---------------------------------------------------------
Renderer* g_renderer = nullptr;
float g_phase = 0.0f;
bool g_animating = true;
bool g_playing_now = false;
bool g_needs_frame = true;
bool g_phase_on = false;

D2D1_COLOR_F g_accent = {0.42f, 0.55f, 0.72f, 1.0f};

// Track text cross-fade. Snapshot stamps are authoritative, so a burst of
// quick track changes can never leave stale text on screen.
std::wstring g_show_title;
std::wstring g_show_artist;
std::wstring g_prev_title;
std::wstring g_prev_artist;
float g_text_t = 1.0f;
uint32_t g_text_stamp = 0;
D2D1_COLOR_F g_accent_target = {0.42f, 0.55f, 0.72f, 1.0f};
uint32_t g_cover_stamp_seen = 0;
float g_cover_alpha = 1.0f;
bool g_has_cover = false;

// ---- lyrics ----
fc::LyricDoc g_lyric;
uint32_t g_lyric_stamp_seen = 0;
int g_lyric_idx = -1;
std::wstring g_lyr1, g_lyr2, g_prev_lyr1, g_prev_lyr2;
float g_lyric_t = 1.0f;
float g_lyric_progress = 1.0f;

// ---- smooth playhead ----------------------------------------------------
// The host reports the playback position about four times a second. Driving the
// karaoke sweep straight from those samples makes it step visibly and makes
// line changes up to one poll interval late, so we keep a local clock that is extrapolated
// every frame and resynced whenever a fresh sample arrives.
double g_clock_base = 0.0;    // reported position, seconds
double g_clock_ms = 0.0;      // QPC seconds at the moment of g_clock_base
bool g_clock_running = false;
long g_clock_stamp = 0;
double g_track_len = 0.0;
// Set when the card itself asked for a pause: the host sample keeps saying
// "playing" for up to one poll interval, and extrapolating past that point is
// what made the lyrics sweep crawl a few more characters after the click.
bool g_clock_hold = false;
double g_clock_hold_until = 0.0;  // QPC seconds: stop trusting the freeze past this
// Position of the last frame that was actually drawn. Freezing on this (instead
// of on a freshly extrapolated value) guarantees the notch cannot move forward
// even if the render timer was a frame or two behind the click.
double g_last_drawn = 0.0;

double qpc_seconds() {
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) ::QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c{};
    ::QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)(freq.QuadPart ? freq.QuadPart : 1);
}

void sync_clock(const PlaybackSnapshot& s) {
    const bool running = s.has_track && s.playing && !s.paused;
    const double now = qpc_seconds();
    if (g_clock_hold) {
        g_track_len = s.length;
        if (!running) {
            // The pause has landed. Keep the position the card is already
            // showing instead of snapping back to the (older, slightly behind)
            // host sample - that would twitch the sweep backwards right after
            // the click. The clock stays stopped until playback resumes.
            g_clock_ms = now;
            g_clock_stamp = s.stamp;
            g_clock_running = false;
            g_clock_hold = false;
            logf("[clock] pause landed, display=%.3f host=%.3f", g_clock_base, s.position);
        } else if (now > g_clock_hold_until) {
            // The pause request evidently never took effect; do not stay
            // frozen while audio keeps running.
            g_clock_base = s.position;
            g_clock_ms = now;
            g_clock_stamp = s.stamp;
            g_clock_running = running;
            g_clock_hold = false;
            logf("[clock] freeze expired, resync to %.3f", s.position);
        }
        // While the sample still claims "playing" (it was taken before the
        // pause was applied), keep the clock frozen - that is the whole point.
        return;
    }
    const double predicted = g_clock_base + (g_clock_running ? (now - g_clock_ms) : 0.0);
    const bool stamp_changed = (s.stamp != g_clock_stamp);
    const bool changed = stamp_changed || (running != g_clock_running);
    // Paused or stopped. The host keeps reporting a *rising* position for a while
    // after a pause (output buffers still draining - measured: 267.70 -> 267.76 ->
    // 268.31 -> 268.94 while paused), so resyncing on that reading is exactly what
    // marched the karaoke sweep a few characters past the pause click. Hold the
    // position we stopped at; only a new track or a seek (stamp change) moves it.
    if (!running) {
        if (g_clock_running || stamp_changed) {
            // Anchor on the frame the user is looking at, not on the host reading.
            double anchor = stamp_changed ? (double)s.position : g_last_drawn;
            if (anchor < (double)s.position && !stamp_changed) anchor = (double)s.position;
            g_clock_base = anchor;
            g_clock_ms = now;
            g_clock_stamp = s.stamp;
            g_clock_running = false;
            logf("[clock] paused, held at %.3f (drawn=%.3f host=%.3f%s)", anchor,
                 g_last_drawn, s.position, stamp_changed ? " stamp changed" : "");
        }
        if (!s.has_track) g_clock_base = 0.0;
        g_track_len = s.length;
        return;
    }
    // The host position sample is up to one polling interval old, so a local
    // clock running slightly ahead of it is expected. Pulling that small lead
    // back every 250 ms would drag the sweep backwards (visible stutter), so we
    // only resync when falling behind, or when the gap is big enough to be a
    // genuine jump (seek, restart).
    const double drift = predicted - (double)s.position;
    const bool drifted = (drift < -0.02) || (drift > 0.30);
    if (changed || drifted) {
        g_clock_base = s.position;
        g_clock_ms = now;
        g_clock_stamp = s.stamp;
        g_clock_running = running;
    }
    g_track_len = s.length;
}

double smooth_position(const PlaybackSnapshot& s) {
    if (!s.has_track) return 0.0;
    double p = g_clock_base;
    if (g_clock_running) p += qpc_seconds() - g_clock_ms;
    if (g_track_len > 0.5 && p > g_track_len) p = g_track_len;
    if (p < 0.0) p = 0.0;
    return p;
}

// Called the instant the user clicks pause: stop the clock where the card is
// currently drawing, instead of letting it run on until the host sample
// catches up (that lag is what moved the karaoke sweep past the pause click).
void freeze_clock(const PlaybackSnapshot& s) {
    // Anchor on what is on screen right now, not on a new extrapolation: the
    // frame the user clicked is the only position they actually saw.
    const double smooth = smooth_position(s);
    g_clock_base = g_last_drawn;
    if (g_clock_base < (double)s.position) g_clock_base = (double)s.position;
    g_clock_ms = qpc_seconds();
    g_clock_hold_until = g_clock_ms + 0.5;
    g_clock_running = false;
    g_clock_hold = true;
    logf("[clock] freeze at %.3f (drawn=%.3f smooth=%.3f host=%.3f)",
         g_clock_base, g_last_drawn, smooth, s.position);
}

// Called the instant the user clicks play: resume right away rather than
// waiting a poll interval with a frozen sweep.
void resume_clock(const PlaybackSnapshot& s) {
    g_clock_base = smooth_position(s);
    g_clock_ms = qpc_seconds();
    g_clock_hold_until = g_clock_ms + 0.5;
    g_clock_running = true;
    g_clock_hold = false;
}

void reset_lyrics() {
    g_lyric.lines.clear();
    g_lyric.has_translation = false;
    g_lyric_idx = -1;
    g_lyr1.clear();
    g_lyr2.clear();
    g_prev_lyr1.clear();
    g_prev_lyr2.clear();
    g_lyric_t = 1.0f;
    g_needs_frame = true;
}

// Tokenised from the track path: keeps the UI thread off foobar2000's API.
void poll_lyrics() {
    std::wstring path, embedded;
    uint32_t stamp = 0;
    const bool have = bridge_lyric_source(path, embedded, stamp);
    if (stamp == g_lyric_stamp_seen) return;   // this track is already handled
    g_lyric_stamp_seen = stamp;
    reset_lyrics();

    if (!have) {
        logf("[lyrics] no source for this track");
        return;
    }

    std::wstring text;
    bool from_file = false;
    if (!path.empty() && load_sidecar_lrc(path, text)) {
        from_file = true;
    } else if (!embedded.empty()) {
        text = embedded;
    }

    if (text.empty()) {
        logf("[lyrics] no source for this track (path=%s)", path.empty() ? "none" : "no .lrc");
        return;
    }
    if (!parse_lyrics(text, g_lyric) || g_lyric.empty()) {
        g_lyric.lines.clear();
        logf("[lyrics] parse produced nothing (from_file=%d)", from_file ? 1 : 0);
        return;
    }
    logf("[lyrics] loaded %u lines from %s, translation=%d", (unsigned)g_lyric.lines.size(),
        from_file ? "sidecar" : "tag", g_lyric.has_translation ? 1 : 0);
    g_needs_frame = true;
}

// Picks the line for the current position; runs on the UI thread each frame.
void track_lyric_line(double position, bool has_track) {
    if (g_lyric.empty() || !has_track) {
        if (!g_lyr1.empty() || !g_lyr2.empty()) {
            g_prev_lyr1 = g_lyr1;
            g_prev_lyr2 = g_lyr2;
            g_lyr1.clear();
            g_lyr2.clear();
            g_lyric_t = 0.0f;
            g_needs_frame = true;
        }
        return;
    }
    const int idx = lyric_index_at(g_lyric, position);
    if (idx != g_lyric_idx) {
        g_prev_lyr1 = g_lyr1;
        g_prev_lyr2 = g_lyr2;
        if (idx >= 0 && (size_t)idx < g_lyric.lines.size()) {
            g_lyr1 = g_lyric.lines[(size_t)idx].text;
            g_lyr2 = g_lyric.lines[(size_t)idx].translation;
        } else {
            g_lyr1.clear();
            g_lyr2.clear();
        }
        g_lyric_idx = idx;
        g_lyric_t = 0.0f;
        g_needs_frame = true;
    }
    if (g_lyric_t < 1.0f) {
        g_lyric_t = (std::min)(1.0f, g_lyric_t + (float)kFrameTickMs / 220.0f);
        g_needs_frame = true;
    }
}

void poll_cover() {
    if (!g_renderer) return;
    std::vector<uint8_t> bytes;
    uint32_t stamp = 0;
    if (!bridge_cover_bytes(bytes, stamp)) return;
    if (stamp == g_cover_stamp_seen) return;
    g_cover_stamp_seen = stamp;

    std::vector<uint8_t> bgra;
    UINT w = 0, h = 0;
    if (!decode_cover_bgra(bytes, bgra, w, h, 512) || bgra.empty()) {
        g_has_cover = false;
        g_cover_alpha = 1.0f;
        g_accent_target = D2D1::ColorF(0.42f, 0.55f, 0.72f);
        // Otherwise the previous track's art stays visible.
        g_renderer->clear_cover(0);
        g_renderer->clear_cover(1);
        logf("[card] no usable cover, placeholder shown");
        g_needs_frame = true;
        return;
    }
    g_renderer->promote_cover();
    g_renderer->set_cover(1, bgra.data(), w, h);
    g_cover_alpha = 0.0f;
    g_has_cover = true;
    g_accent_target = palette_vibrant(bgra.data(), w, h);
    logf("[card] cover %ux%u accent=(%.2f,%.2f,%.2f)", w, h,
        g_accent_target.r, g_accent_target.g, g_accent_target.b);
    g_needs_frame = true;
}

float lerpf(float a, float b, float t) { return a + (b - a) * t; }

// Combined fade: idle dimming and the docking fade-out multiply together so the
// acrylic tint and the painted card always agree.
float card_alpha() { return g_opacity * g_dock_fade; }

// Eased tuck value 0..1, the same curve that drives the window position.
float dock_ease(float tuck) {
    if (tuck < 0.0f) tuck = 0.0f;
    if (tuck > 1.0f) tuck = 1.0f;
    return tuck * tuck * tuck * (tuck * (tuck * 6.0f - 15.0f) + 10.0f);
}

// Body fade, deliberately leading the slide a little: a fade tied strictly to the
// quintic position curve kept the card invisible until the last few frames, which
// read as a hard pop. This finishes the fade at ~77 % of the travel instead.
int dock_fade_mode() {
    static int mode = 0;
    if (mode == 0) {
        wchar_t buf[16] = {};
        size_t got = 0;
        _wgetenv_s(&got, buf, 16, L"FC_FADE");
        mode = got > 0 ? _wtoi(buf) : 1;
        if (mode < 1 || mode > 3) mode = 1;
    }
    return mode;
}

float dock_fade(float tuck) {
    const int mode = dock_fade_mode();
    float f;
    if (mode == 1) {
        f = tuck;                     // fades across the whole slide, eases out at the end
    } else if (mode == 2) {
        f = (tuck - 0.45f) / 0.50f;   // solid while travelling, resolves late
    } else {
        f = (tuck - 0.60f) / 0.40f;   // appears at the destination
    }
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    return f * f * (3.0f - 2.0f * f);
}

float body_alpha_now() { return 1.0f - dock_fade(g_dock_t); }

// Brightness actually drawn this frame. The configured idle dim is lifted back to
// fully opaque as the card tucks away, so the album cover always ends up at its
// normal opacity while the card body keeps fading out.
float effective_opacity() {
    float tuck = g_dock_t;
    if (tuck < 0.0f) tuck = 0.0f;
    if (tuck > 1.0f) tuck = 1.0f;
    const float ease = tuck * tuck * tuck * (tuck * (tuck * 6.0f - 15.0f) + 10.0f);
    return g_opacity + (1.0f - g_opacity) * ease;
}

void apply_backdrop(float alpha) {
    if (!g_renderer) return;
    // Dark glass base blended slightly towards the accent colour taken from the cover.
    const D2D1_COLOR_F base = {0.085f, 0.095f, 0.125f, 1.0f};
    D2D1_COLOR_F tint = {
        0.085f + (g_accent.r - 0.085f) * 0.16f,
        0.095f + (g_accent.g - 0.095f) * 0.16f,
        0.125f + (g_accent.b - 0.125f) * 0.16f,
        1.0f};
    (void)base;
    // The acrylic sheet covers the whole window, so it has to fade out together
    // with the card body while the card tucks away; otherwise a grey plate is
    // left sitting around the cover. Follows the same eased curve as the slide.
    float tuck = g_dock_t;
    if (tuck < 0.0f) tuck = 0.0f;
    if (tuck > 1.0f) tuck = 1.0f;
    const float ease = tuck * tuck * tuck * (tuck * (tuck * 6.0f - 15.0f) + 10.0f);  // same as ease5()
    const float body = 1.0f - ease;
    const float a = 0.45f * effective_opacity() * body;
    (void)alpha;
    const bool on = body > 0.02f;

    // Quantise: SetWindowCompositionAttribute is a DWM round trip, no need to
    // call it 60 times a second for 2 % steps.
    static bool last_on = false;
    static float last_a = -1.0f;
    if (on == last_on && (a > last_a ? a - last_a : last_a - a) < 0.02f) return;
    last_on = on;
    last_a = a;
    g_renderer->set_backdrop(on, tint, on ? a : 0.0f);
}

std::wstring fmt_time(double sec) {
    if (sec < 0.5) return L"--:--";
    int total = (int)(sec + 0.5);
    wchar_t buf[32];
    swprintf_s(buf, L"%d:%02d", total / 60, total % 60);
    return buf;
}

void build_visual(CardVisual& v) {
    PlaybackSnapshot s;
    bridge_snapshot(s);

    if (s.stamp != g_text_stamp) {
        g_text_stamp = s.stamp;
        if (g_show_title != s.title || g_show_artist != s.artist) {
            g_prev_title = g_show_title;
            g_prev_artist = g_show_artist;
            g_show_title = s.title;
            g_show_artist = s.artist;
            if (!g_prev_title.empty() || !g_prev_artist.empty()) g_text_t = 0.0f;
        }
    }
    v.title = g_show_title;
    v.artist = g_show_artist;
    v.prev_title = g_prev_title;
    v.prev_artist = g_prev_artist;
    v.text_t = g_text_t;
    v.empty_text = L"\u672A\u5728\u64AD\u653E";
    if (!s.has_track) {
        // Nothing loaded yet: show the idle hint instead of "unknown track".
        v.title = v.empty_text;
        v.prev_title.clear();
        v.artist.clear();
        v.prev_artist.clear();
        v.text_t = 1.0f;
    }
    v.has_track = s.has_track;
    v.playing = s.playing;
    g_playing_now = s.has_track && s.playing && !s.paused;
    v.paused = s.paused;
    const double pos = smooth_position(s);
    g_last_drawn = pos;
    v.has_progress = s.length > 0.5;
    v.progress = (s.length > 0.5) ? (float)(pos / s.length) : 0.0f;
    if (v.progress < 0.0f) v.progress = 0.0f;
    if (v.progress > 1.0f) v.progress = 1.0f;
    v.time_text = fmt_time(pos) + L" / " + fmt_time(s.length);
    v.opacity = effective_opacity();
    v.offset_x = g_dock_off;
    float tuck = g_dock_t; if (tuck < 0.0f) tuck = 0.0f; if (tuck > 1.0f) tuck = 1.0f;
    // Position, body fade and glow all run off the same eased value, so the slide
    // and the fade stay locked together and reversing mid-flight is seamless.
    const float ease = tuck * tuck * tuck * (tuck * (tuck * 6.0f - 15.0f) + 10.0f);
    const float tuck_e = ease;
    v.dock_glow = tuck_e;
    v.dock_t = tuck;
    v.dock_dim = 1.0f;          // the album cover keeps its normal opacity
    v.body_alpha = 1.0f - dock_fade(tuck);
    v.hover = g_hover_t;
    v.hot_button = g_hot_button;
    v.hot_progress = g_hot_bar;
    v.cover_hot = g_hot_cover;
    v.seeking = g_seeking;
    if (g_seeking) {
        v.progress = g_seek_preview;
        v.has_progress = true;
    }
    v.accent = g_accent;
    v.phase = g_phase;
    v.has_cover = g_has_cover;
    v.cover_alpha = g_cover_alpha;

    track_lyric_line(pos, s.has_track);
    g_lyric_progress = line_progress(g_lyric, g_lyric_idx, pos);
    v.has_lyrics = !g_lyr1.empty() || !g_lyr2.empty() || !g_prev_lyr1.empty() ||
                   !g_prev_lyr2.empty();
    v.lyric1 = g_lyr1;
    v.lyric2 = g_lyr2;
    v.prev_lyric1 = g_prev_lyr1;
    v.prev_lyric2 = g_prev_lyr2;
    v.lyric_t = g_lyric_t;
    v.lyric_progress = g_lyric_progress;
}

void render_frame(HWND hwnd) {
    if (!g_renderer) return;
    // Ease the glass tint towards the colour of the current cover.
    const float k = 1.0f - std::pow(0.86f, (float)kFrameTickMs / 16.0f);
    const float dr = g_accent_target.r - g_accent.r;
    const float dg = g_accent_target.g - g_accent.g;
    const float db = g_accent_target.b - g_accent.b;
    if (std::fabs(dr) + std::fabs(dg) + std::fabs(db) > 0.002f) {
        g_accent.r = lerpf(g_accent.r, g_accent_target.r, k);
        g_accent.g = lerpf(g_accent.g, g_accent_target.g, k);
        g_accent.b = lerpf(g_accent.b, g_accent_target.b, k);
        apply_backdrop(card_alpha());
    }
    if (g_text_t < 1.0f) {
        g_text_t = (std::min)(1.0f, g_text_t + (float)kFrameTickMs / 240.0f);
        g_needs_frame = true;
    }
    if (g_cover_alpha < 1.0f) {
        g_cover_alpha = (std::min)(1.0f, g_cover_alpha + (float)kFrameTickMs / 260.0f);
    }
    CardVisual v;
    build_visual(v);
    if (!g_renderer->frame(v)) {
        logf("[render] frame failed");
    }
    ::ValidateRect(hwnd, nullptr);
}

struct VisibleAreaCtx {
    const RECT* r;
    int visible;
};

BOOL CALLBACK visible_area_monitor(HMONITOR mon, HDC, LPRECT, LPARAM param) {
    auto* ctx = reinterpret_cast<VisibleAreaCtx*>(param);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(mon, &mi)) return TRUE;
    RECT is{};
    if (::IntersectRect(&is, &mi.rcWork, ctx->r)) {
        ctx->visible += (is.right - is.left) * (is.bottom - is.top);
    }
    return TRUE;
}

// A card saved on a monitor that is no longer attached would sit off screen and
// be impossible to click. Keep at least a third of it inside a real work area.
bool mostly_offscreen(const RECT& r) {
    VisibleAreaCtx ctx{&r, 0};
    ::EnumDisplayMonitors(nullptr, nullptr, visible_area_monitor, (LPARAM)&ctx);
    const int area = (r.right - r.left) * (r.bottom - r.top);
    return area <= 0 || ctx.visible * 3 < area;
}

Layout sanitize(Layout in) {
    if (in.w < 200 || in.w > 4000) in.w = 640;
    if (in.h < 80 || in.h > 2000) in.h = 208;
    RECT r{in.x, in.y, in.x + in.w, in.y + in.h};
    if (in.valid && !mostly_offscreen(r)) return in;
    if (in.valid) {
        logf("[layout] stored position %d,%d is off screen, moving to the default spot",
            (int)in.x, (int)in.y);
    }
    RECT wa{};
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    in.x = wa.right - in.w - 24;
    in.y = wa.bottom - in.h - 24;
    in.valid = 0;   // keep it unsaved; the UI thread stores real values on drag/resize
    return in;
}

void apply_visibility(HWND hwnd, bool show) {
    if (!hwnd) return;
    if (show) {
        ::ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        ::SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else {
        ::ShowWindow(hwnd, SW_HIDE);
    }
}

void watchdog(HWND hwnd) {
    const bool visible = ::IsWindowVisible(hwnd) != 0;
    const bool iconic = ::IsIconic(hwnd) != 0;
    const bool desired = g_desiredShown.load();

    if (!g_watch.initialized || visible != g_watch.visible || iconic != g_watch.iconic) {
        g_watch.initialized = true;
        g_watch.visible = visible;
        g_watch.iconic = iconic;
        logf("[watchdog] hwnd=%p visible=%d iconic=%d desired=%d", (void*)hwnd,
            (int)visible, (int)iconic, (int)desired);
    }

    if (desired && (!visible || iconic)) {
        logf("[watchdog] restoring card window (visible=%d iconic=%d)", (int)visible, (int)iconic);
        apply_visibility(hwnd, true);
    } else if (!desired && visible) {
        logf("[watchdog] hiding card window on request");
        apply_visibility(hwnd, false);
    }
}

// Clips the window (and the native acrylic backdrop it carries) to the same
// rounded shape the renderer paints, so the corners never show a dark rim.
void update_window_region(HWND hwnd) {
    RECT rc{};
    ::GetWindowRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    const double dpi = (double)::GetDpiForWindow(hwnd) / 96.0;
    int radius = (int)(h * 0.086 * dpi + 0.5);
    if (radius < 8) radius = 8;
    if (radius > h / 2) radius = h / 2;
    (void)radius;
    const int corner = 2;   // DWMWCP_ROUND
    ::DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof(corner));
}

void jump_to_default_layout(HWND hwnd) {
    Layout def = sanitize(Layout{});
    ::SetWindowPos(hwnd, nullptr, def.x, def.y, def.w, def.h, SWP_NOZORDER | SWP_NOACTIVATE);
    g_cfgLayout.set(Layout{});
    g_animating = true;
    logf("[wnd] layout reset to (%d,%d,%d,%d)", def.x, def.y, def.w, def.h);
}

float dip_scale(HWND hwnd) {
    UINT dpi = ::GetDpiForWindow(hwnd);
    if (dpi == 0) dpi = 96;
    return 96.0f / (float)dpi;
}

Renderer::Layout layout_now(HWND hwnd) {
    RECT rc{};
    ::GetClientRect(hwnd, &rc);
    const float s = dip_scale(hwnd);
    return Renderer::compute_layout((float)(rc.right - rc.left) * s, (float)(rc.bottom - rc.top) * s);
}

bool hit_button(const Renderer::Layout& L, float x, float y) {
    for (int i = 0; i < 4; ++i) {
        const float dx = x - L.button_cx(i);
        const float dy = y - L.button_cy;
        const float r = L.button_r + 9.0f;
        if (dx * dx + dy * dy <= r * r) return true;
    }
    return false;
}

int which_button(const Renderer::Layout& L, float x, float y) {
    for (int i = 0; i < 4; ++i) {
        const float dx = x - L.button_cx(i);
        const float dy = y - L.button_cy;
        const float r = L.button_r + 9.0f;
        if (dx * dx + dy * dy <= r * r) return i;
    }
    return -1;
}

bool hit_bar(const Renderer::Layout& L, float x, float y) {
    return x >= L.bar_left - 10.0f && x <= L.bar_right + 10.0f && y >= L.bar_y - 12.0f &&
           y <= L.bar_y + L.bar_h + 12.0f;
}

bool hit_cover(const Renderer::Layout& L, float x, float y) {
    return x >= L.cover_x && x <= L.cover_x + L.cover_size && y >= L.cover_y &&
           y <= L.cover_y + L.cover_size;
}

float bar_fraction(const Renderer::Layout& L, float x) {
    const float span = L.bar_right - L.bar_left;
    if (span <= 1.0f) return 0.0f;
    float f = (x - L.bar_left) / span;
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    return f;
}

void update_hot(HWND hwnd, int px, int py) {
    const Renderer::Layout L = layout_now(hwnd);
    const float s = dip_scale(hwnd);
    const float x = (float)px * s;
    const float y = (float)py * s;
    const int btn = which_button(L, x, y);
    const bool bar = (btn < 0) && hit_bar(L, x, y);
    const bool cover = (btn < 0) && !bar && hit_cover(L, x, y);
    if (btn != g_hot_button || bar != g_hot_bar || cover != g_hot_cover) {
        g_hot_button = btn;
        g_hot_bar = bar;
        g_hot_cover = cover;
        g_needs_frame = true;
    }
    if (g_seeking) {
        g_seek_preview = bar_fraction(L, x);
        g_needs_frame = true;
    }
}

void run_button(HWND hwnd, int index) {
    switch (index) {
    case 0: bridge_prev(); break;
    case 1: {
        // Freeze/resume the card's own lyric clock at click time. The SDK command
        // is queued on the host thread, so the latest sample can lag one poll.
        PlaybackSnapshot s; bridge_snapshot(s);
        const bool was_playing = s.has_track && s.playing && !s.paused;
        if (was_playing) freeze_clock(s);
        else resume_clock(s);
        bridge_play_or_pause();
        break;
    }
    case 2: bridge_next(); break;
    case 3: {
        const Renderer::Layout L = layout_now(hwnd);
        const float s = dip_scale(hwnd);
        POINT anchor{
            (LONG)std::lround(L.button_cx(3) / s),
            (LONG)std::lround((L.button_cy - L.button_r) / s)
        };
        if (::ClientToScreen(hwnd, &anchor)) {
            RECT button{anchor.x - 1, anchor.y, anchor.x + 1,
                anchor.y + (LONG)std::lround(2.0f * L.button_r / s)};
            out_switch_request_menu(hwnd, button);
        }
        break;
    }
    default: break;
    }
    logf("[ui] button %d", index);
    g_needs_frame = true;
}

void save_layout_now(HWND hwnd) {
    RECT rc{};
    if (!::GetWindowRect(hwnd, &rc)) return;
    Layout l{};
    l.valid = 1;
    l.x = rc.left;
    l.y = rc.top;
    l.w = rc.right - rc.left;
    l.h = rc.bottom - rc.top;
    if (l.w < 200 || l.h < 80) return;
    g_cfgLayout.set(l);
}

// WM_MOUSELEAVE can get lost when the window is moved out from under the
// cursor (docking, monitor changes), which used to leave the card stuck in the
// "hovered" state: never dimming and never tucking away. Polling the cursor
// keeps the hover state honest.
void refresh_hover(HWND hwnd) {
    POINT pt{};
    if (!::GetCursorPos(&pt)) return;
    RECT rc{};
    if (!::GetWindowRect(hwnd, &rc)) return;
    const bool inside = ::PtInRect(&rc, pt) != 0 && ::WindowFromPoint(pt) == hwnd;
    if (inside == g_hover) return;
    g_hover = inside;
    g_last_mouse = ::GetTickCount();
    if (!inside) {
        g_hot_button = -1;
        g_hot_bar = false;
        g_hot_cover = false;
    }
}

void tick_interaction(HWND hwnd) {
    const DWORD now = ::GetTickCount();
    const DWORD delay = (DWORD)(g_cfgFadeDelay.get() < 0 ? 0 : g_cfgFadeDelay.get());
    const bool idle = !g_hover && !g_seeking && (now - g_last_mouse) >= delay;
    const float dim = (float)g_cfgDimPercent.get() / 100.0f;
    // While a track plays the card stays fully lit, so it reads at a glance
    // instead of fading away. With nothing playing it dims as configured.
    // During a dock/undock slide we leave g_opacity alone: the dock animation owns
    // the brightness then, so it can hold the cover at full opacity.
    float target_op;
    if (g_dock != DS_FULL) {
        target_op = g_opacity;                 // frozen, the slide drives the fade
    } else if (g_playing_now || now < g_hold_lit_until) {
        target_op = 1.0f;
    } else {
        target_op = idle ? (dim < 0.15f ? 0.15f : dim) : 1.0f;
    }
    const float target_hover = g_hover ? 1.0f : 0.0f;

    // Time-based easing instead of a fixed per-frame step, so the fade looks the
    // same at any frame rate and never snaps at the end.
    const float k = 1.0f - std::exp(-(float)kFrameTickMs / 1000.0f / 0.16f);
    bool changed = false;
    if (std::fabs(g_opacity - target_op) > 0.0015f) {
        g_opacity += (target_op - g_opacity) * k;
        if (std::fabs(g_opacity - target_op) <= 0.003f) g_opacity = target_op;
        changed = true;
    }
    if (std::fabs(g_hover_t - target_hover) > 0.0015f) {
        g_hover_t += (target_hover - g_hover_t) * k;
        if (std::fabs(g_hover_t - target_hover) <= 0.003f) g_hover_t = target_hover;
        changed = true;
    }
    if (changed) {
        g_needs_frame = true;
        apply_backdrop(card_alpha());
    }
    (void)hwnd;
}

// ---- edge docking ------------------------------------------------------
const float kDockFadeMs = 260.0f;
const float kDockSlideMs = 520.0f;
const DWORD kDockGraceMs = 900;   // let the last fade settle before tucking away

float ease5(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

// Works out where the card has to sit so that exactly the album cover stays on
// screen, plus the scene offset that pulls the cover into that strip.
void dock_measure(HWND hwnd) {
    RECT rc{};
    if (!g_rest_valid) {
        ::GetWindowRect(hwnd, &rc);
        g_rest_rect = rc;
        g_rest_valid = true;
    }
    const RECT r = g_rest_rect;
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;

    const float s = dip_scale(hwnd);
    const float to_px = 1.0f / s;
    const Renderer::Layout L =
        Renderer::compute_layout((float)w * s, (float)h * s);
    int cover_px = (int)(L.cover_size * to_px + 0.5f);
    if (cover_px < 24) cover_px = 24;
    if (cover_px > w) cover_px = w;

    HMONITOR mon = ::MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(mon, &mi)) mi.rcWork = r;

    int side = (int)g_cfgDockSide.get();
    if (side != 0 && side != 1) {
        const int mid = (mi.rcWork.left + mi.rcWork.right) / 2;
        side = (r.left + w / 2 < mid) ? 1 : 0;
    }
    g_dock_side_now = side;

    const int pad_px = (int)(L.cover_x * to_px + 0.5f);
    // Leave a little room on the visible side so the cover can glow softly
    // outwards instead of running straight into the screen edge.
    const float margin_dip = 16.0f;
    const int margin_px = (int)(margin_dip * to_px + 0.5f);
    const int strip_px = cover_px + margin_px;
    if (side == 0) {
        // Right edge: the leftmost `strip_px` pixels stay visible, so shift the
        // card left by the cover's own left margin to fill that strip exactly.
        g_dock_x = mi.rcWork.right - strip_px;
        g_dock_off_full = margin_dip - L.cover_x;
        (void)pad_px;
    } else {
        // Left edge: the rightmost `strip_px` pixels stay visible.
        g_dock_x = mi.rcWork.left - (w - strip_px);
        g_dock_off_full = L.w - L.cover_size - margin_dip - L.cover_x;
    }
    g_dock_y = r.top;
    if (g_dock_y < mi.rcWork.top) g_dock_y = mi.rcWork.top;
    if (g_dock_y + h > mi.rcWork.bottom) {
        g_dock_y = (mi.rcWork.bottom - h > mi.rcWork.top) ? mi.rcWork.bottom - h
                                                          : mi.rcWork.top;
    }
}

void dock_apply(HWND hwnd) {
    const float e = ease5(g_dock_t);
    const int x = (int)(lerpf((float)g_rest_rect.left, (float)g_dock_x, e) + 0.5f);
    const int y = (int)(lerpf((float)g_rest_rect.top, (float)g_dock_y, e) + 0.5f);
    g_dock_off = g_dock_off_full * e;
    ::SetWindowPos(hwnd, nullptr, x, y, 0, 0,
        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void dock_begin(HWND hwnd) {
    if (g_dock != DS_FULL) return;
    RECT rc{};
    if (!::GetWindowRect(hwnd, &rc)) return;
    g_rest_rect = rc;
    g_rest_valid = true;
    dock_measure(hwnd);
    g_dock = DS_SLIDE_OUT;
    apply_backdrop(card_alpha());
    g_dock_fade = 1.0f;
    g_dock_t = 0.0f;
    g_dock_off = 0.0f;
    g_needs_frame = true;
    logf("[dock] tuck away: x=%d -> %d y=%d side=%d off=%.1f", (int)rc.left,
        g_dock_x, g_dock_y, g_dock_side_now, g_dock_off_full);
}

void dock_expand(HWND hwnd) {
    g_dock_pending = false;
    // Expanding counts as activity: restart the "leave the card alone for a while"
    // clock, otherwise a paused player would tuck the card straight back in.
    g_dock_ready_at = ::GetTickCount() + kDockGraceMs;
    g_last_mouse = ::GetTickCount();
    if (g_dock == DS_FULL || g_dock == DS_SLIDE_IN || g_dock == DS_FADE_IN) return;
    if (g_dock == DS_FADE_OUT) {
        g_dock = DS_FADE_IN;   // still at rest, just fade back in
    } else {
        g_dock = DS_SLIDE_IN;  // sliding out, reverse it
    }
    g_needs_frame = true;
    logf("[dock] pull back out (t=%.2f fade=%.2f)", g_dock_t, g_dock_fade);
}

// One animation step, driven by the 16 ms frame timer.
void dock_tick(HWND hwnd) {
    const float dt = (float)kFrameTickMs;
    switch (g_dock) {
    case DS_FULL:
    case DS_HIDDEN:
        return;
    case DS_FADE_OUT:
        g_dock_fade -= dt / kDockFadeMs;
        if (g_dock_fade <= 0.0f) {
            g_dock_fade = 0.0f;
            g_dock = DS_SLIDE_OUT;
    apply_backdrop(card_alpha());
        }
        break;
    case DS_SLIDE_OUT:
        g_dock_t += dt / kDockSlideMs;
        if (g_dock_t >= 1.0f) {
            g_dock_t = 1.0f;
            g_dock = DS_HIDDEN;
            logf("[dock] tucked away, cover left at x=%d", g_dock_x);
            apply_backdrop(card_alpha());
        }
        dock_apply(hwnd);
        break;
    case DS_FADE_DOCKED:
        g_dock_fade += dt / kDockFadeMs;
        if (g_dock_fade >= 1.0f) {
            g_dock_fade = 1.0f;
            g_dock = DS_HIDDEN;
            logf("[dock] tucked away, cover left at x=%d", g_dock_x);
        }
        break;
    case DS_SLIDE_IN:
        g_dock_t -= dt / kDockSlideMs;
        if (g_dock_t <= 0.0f) {
            g_dock_t = 0.0f;
            g_dock = DS_FULL;
            g_dock_off = 0.0f;
            g_hold_lit_until = ::GetTickCount() + 1800;
            logf("[dock] fully expanded");
            apply_backdrop(card_alpha());
        }
        dock_apply(hwnd);
        break;
    case DS_FADE_IN:
        g_dock_fade += dt / kDockFadeMs;
        if (g_dock_fade >= 1.0f) {
            g_dock_fade = 1.0f;
            g_dock = DS_FULL;
            g_dock_off = 0.0f;
            logf("[dock] fully expanded");
        }
        break;
    }
    apply_backdrop(card_alpha());
    g_needs_frame = true;
}

// Decides when to tuck away / pull out; called from the playback poll timer.
void dock_logic(HWND hwnd, const PlaybackSnapshot& s, DWORD now) {
    if (!g_cfgDockOn.get()) {
        g_dock_pending = false;
        if (g_dock != DS_FULL) dock_expand(hwnd);
        return;
    }
    const bool playing = s.has_track && s.playing && !s.paused;
    // Anything that is not actual playback (stop, end of list, pause) counts as
    // "nothing is playing", so the card fades out and tucks away; it comes
    // straight back the moment playback resumes.
    const bool wants_dock = !s.has_track || !s.playing || s.paused;

    if (playing || g_hover) {
        g_dock_pending = false;
        g_dock_ready_at = now + kDockGraceMs;
        if (g_dock != DS_FULL) dock_expand(hwnd);
        return;
    }
    if (!wants_dock) {
        g_dock_pending = false;
        if (g_dock != DS_FULL) dock_expand(hwnd);
        return;
    }
    if (g_dock == DS_FADE_OUT || g_dock == DS_SLIDE_OUT || g_dock == DS_FADE_DOCKED ||
        g_dock == DS_HIDDEN) {
        return;
    }
    // Still sliding back in: do not start counting down yet, the full-delay timer
    // begins once the card has settled.
    if (g_dock == DS_SLIDE_IN || g_dock == DS_FADE_IN) {
        g_dock_pending = false;
        return;
    }

    DWORD delay = (DWORD)(g_cfgFadeDelay.get() < 200 ? 200 : g_cfgFadeDelay.get());
    const DWORD leave_at = (DWORD)g_last_mouse + delay;
    if (!g_dock_pending) {
        g_dock_pending = true;
        g_dock_ready_at = now + kDockGraceMs;
        return;
    }
    if (now >= leave_at && now >= g_dock_ready_at) {
        g_dock_pending = false;
        if (g_dock == DS_FULL) {
            dock_begin(hwnd);
        } else if (g_dock == DS_SLIDE_IN) {
            // Still pulling back out: flip direction on the spot and keep the
            // current tuck value, so it reverses smoothly without jumping back to
            // the expanded position first.
            g_dock = DS_SLIDE_OUT;
            g_needs_frame = true;
            logf("[dock] reverse to tuck away (t=%.2f)", g_dock_t);
        }
    }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (out_switch_handle_menu_message(hwnd, msg, lp)) return 0;
    switch (msg) {
    case WM_CREATE: {
        logf("[wnd] WM_CREATE hwnd=%p tid=%lu", (void*)hwnd, (unsigned long)::GetCurrentThreadId());
        return 0;
    }
    case WM_SHOWWINDOW:
        logf("[wnd] WM_SHOWWINDOW show=%d status=%d", (int)wp, (int)lp);
        return 0;
    case WM_NCCALCSIZE:
        // Client area covers the whole window: the caption frame exists only so
        // DWM rounds the window and clips the acrylic backdrop, but it is never painted.
        if (lp) {
            NCCALCSIZE_PARAMS* p = (NCCALCSIZE_PARAMS*)lp;
            if (wp) {
                p->rgrc[0] = p->rgrc[1];
            }
        }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        if (mmi) {
            mmi->ptMinTrackSize.x = 420;
            mmi->ptMinTrackSize.y = 150;
        }
        return 0;
    }
    case WM_EXITSIZEMOVE:
        if (g_dock == DS_FULL) {
            RECT r{};
            if (::GetWindowRect(hwnd, &r)) {
                g_rest_rect = r;
                g_rest_valid = true;
            }
            save_layout_now(hwnd);
        }
        g_needs_frame = true;
        return 0;
    case WM_TIMER:
        if (wp == 1) watchdog(hwnd);
        else if (wp == 2) {
            tick_interaction(hwnd);
            dock_tick(hwnd);
            if (g_phase_on) {
                g_phase += (float)kFrameTickMs / 9000.0f;
                if (g_phase > 1.0f) g_phase -= 1.0f;
            }
            if (g_needs_frame || g_phase_on) {
                g_needs_frame = false;
                render_frame(hwnd);
            }
        } else if (wp == 3) {
            refresh_hover(hwnd);
            bridge_request_position();
            poll_cover();
            poll_lyrics();
            PlaybackSnapshot s;
            bridge_snapshot(s);
            sync_clock(s);
            dock_logic(hwnd, s, ::GetTickCount());
            g_phase_on = s.playing && !s.paused;
            g_needs_frame = true;
            if (g_animating) g_needs_frame = true;
        }
        return 0;
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) {
            logf("[wnd] WM_SIZE SIZE_MINIMIZED");
        } else if (wp != SIZE_MINIMIZED && g_renderer) {
            RECT rc{};
            ::GetClientRect(hwnd, &rc);
            const UINT dpi = ::GetDpiForWindow(hwnd);
            g_renderer->resize((UINT)(rc.right - rc.left), (UINT)(rc.bottom - rc.top), dpi);
            update_window_region(hwnd);
            if (g_dock != DS_FULL) {
                // Cover size changes with the card: re-aim the docked strip.
                dock_measure(hwnd);
                dock_apply(hwnd);
            }
            g_animating = true;
        }
        return 0;
    case WM_FC_CMD:
        logf("[wnd] WM_FC_CMD %u", (unsigned)wp);
        if (wp == 3) {
            jump_to_default_layout(hwnd);
        } else if (wp == 7) {
                dock_begin(hwnd);
            } else if (wp == 8) {
                dock_expand(hwnd);
            } else if (wp == 9) {
                // Diagnostics: cycle the dock side (right / left / nearest).
                core_set_dock_side(((int)g_cfgDockSide.get() + 1) % 3);
                logf("[dock] side -> %d", (int)g_cfgDockSide.get());
                if (g_dock != DS_FULL) {
                    dock_measure(hwnd);
                    dock_apply(hwnd);
                }
        } else {
            // Keep the watchdog's intent in sync so it does not re-show us.
            g_desiredShown.store(wp == 1);
            apply_visibility(hwnd, wp == 1);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        ::BeginPaint(hwnd, &ps);
        ::EndPaint(hwnd, &ps);
        render_frame(hwnd);
        return 0;
    }
    case WM_DISPLAYCHANGE: {
        RECT rc{};
        if (::GetWindowRect(hwnd, &rc) && mostly_offscreen(rc)) {
            logf("[layout] monitor layout changed, card was off screen: recentring");
            jump_to_default_layout(hwnd);
        }
        return 0;
    }
    case WM_DPICHANGED: {
        RECT* rc = (RECT*)lp;
        if (rc) ::SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left,
            rc->bottom - rc->top, SWP_NOZORDER | SWP_NOACTIVATE);
        g_animating = true;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST: {
        // While tucked into the edge only the cover strip is on screen; it should
        // behave like a plain button (no resize borders, no drag).
        if (g_dock != DS_FULL) return HTCLIENT;
        RECT rc{};
        ::GetWindowRect(hwnd, &rc);
        const int x = (int)(short)LOWORD(lp);
        const int y = (int)(short)HIWORD(lp);
        const int b = 6;
        const bool left = x >= rc.left && x < rc.left + b;
        const bool right = x <= rc.right && x > rc.right - b;
        const bool top = y >= rc.top && y < rc.top + b;
        const bool bottom = y <= rc.bottom && y > rc.bottom - b;
        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
        return HTCLIENT;
    }
    case WM_MOUSEMOVE: {
        if (!g_tracking_leave) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            ::TrackMouseEvent(&tme);
            g_tracking_leave = true;
        }
        g_last_mouse = ::GetTickCount();
        if (!g_hover) {
            g_hover = true;
            g_needs_frame = true;
        }
        if (g_dock == DS_HIDDEN) dock_expand(hwnd);
        if (g_cover_pressed) {
            const float s = dip_scale(hwnd);
            const float x = (float)(int)(short)LOWORD(lp) * s;
            const float y = (float)(int)(short)HIWORD(lp) * s;
            const float dx = x - g_cover_press_x;
            const float dy = y - g_cover_press_y;
            if (dx * dx + dy * dy > 36.0f) {
                // The pointer travelled: this is a window drag, not a click.
                g_cover_pressed = false;
                POINT pt{};
                ::GetCursorPos(&pt);
                ::ReleaseCapture();
                g_drag_armed = true;
                ::SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(pt.x, pt.y));
                g_drag_armed = false;
                return 0;
            }
        }
        update_hot(hwnd, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking_leave = false;
        g_hover = false;
        g_hot_button = -1;
        g_hot_bar = false;
        g_hot_cover = false;
        g_last_mouse = ::GetTickCount();
        g_needs_frame = true;
        return 0;
    case WM_LBUTTONDOWN: {
        if (g_dock != DS_FULL) {
            // Clicking the tucked-away cover pulls the card back out.
            dock_expand(hwnd);
            return 0;
        }
        const Renderer::Layout L = layout_now(hwnd);
        const float s = dip_scale(hwnd);
        const float x = (float)(int)(short)LOWORD(lp) * s;
        const float y = (float)(int)(short)HIWORD(lp) * s;
        const int btn = which_button(L, x, y);
        if (btn >= 0) {
            g_pressed_button = btn;
            ::SetCapture(hwnd);
            g_needs_frame = true;
            return 0;
        }
        if (hit_bar(L, x, y)) {
            g_seeking = true;
            g_seek_preview = bar_fraction(L, x);
            ::SetCapture(hwnd);
            g_needs_frame = true;
            return 0;
        }
        if (hit_cover(L, x, y)) {
            // Album art: a click asks NeoESLyric for full-screen lyrics, but the
            // cover still doubles as a drag handle, so the call waits for the
            // button to come up (a move past a few DIPs turns this into a drag).
            g_cover_pressed = true;
            g_cover_press_x = x;
            g_cover_press_y = y;
            ::SetCapture(hwnd);
            g_needs_frame = true;
            return 0;
        }
        // Empty glass drags the window with the native move loop. The screen
        // point matters: without it the loop uses (0,0) as the grab origin.
        POINT pt{};
        ::GetCursorPos(&pt);
        g_drag_armed = true;
        ::ReleaseCapture();
        ::SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(pt.x, pt.y));
        g_drag_armed = false;
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        const Renderer::Layout L = layout_now(hwnd);
        const float s = dip_scale(hwnd);
        const float x = (float)(int)(short)LOWORD(lp) * s;
        const float y = (float)(int)(short)HIWORD(lp) * s;
        if (g_dock != DS_FULL || hit_cover(L, x, y)) {
            logf("[ui] cover double click -> NeoESLyric fullscreen lyrics");
            neo_lyrics::ensure_fullscreen();
            return 0;
        }
        if (which_button(L, x, y) >= 0 || hit_bar(L, x, y)) return 0;
        // Double click on empty glass opens the settings page instead of dragging.
        logf("[ui] double click -> preferences");
        fb2k::inMainThread([] { fc::open_prefs_page(); });
        return 0;
    }
    case WM_LBUTTONUP: {
        const Renderer::Layout L = layout_now(hwnd);
        const float s = dip_scale(hwnd);
        const float x = (float)(int)(short)LOWORD(lp) * s;
        const float y = (float)(int)(short)HIWORD(lp) * s;
        if (g_cover_pressed) {
            g_cover_pressed = false;
            if (::GetCapture() == hwnd) ::ReleaseCapture();
            if (hit_cover(L, x, y)) {
                logf("[ui] cover click -> NeoESLyric fullscreen lyrics");
                neo_lyrics::ensure_fullscreen();
            }
            g_needs_frame = true;
            return 0;
        }
        if (g_pressed_button >= 0) {
            const int pressed = g_pressed_button;
            g_pressed_button = -1;
            if (::GetCapture() == hwnd) ::ReleaseCapture();
            if (which_button(L, x, y) == pressed) run_button(hwnd, pressed);
            return 0;
        }
        if (g_seeking) {
            g_seeking = false;
            if (::GetCapture() == hwnd) ::ReleaseCapture();
            bridge_seek_fraction(bar_fraction(L, x));
            g_needs_frame = true;
            return 0;
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        g_pressed_button = -1;
        g_seeking = false;
        g_cover_pressed = false;
        g_needs_frame = true;
        return 0;
    case WM_DESTROY:
        logf("[wnd] WM_DESTROY");
        ::KillTimer(hwnd, 1);
        ::KillTimer(hwnd, 2);
        ::KillTimer(hwnd, 3);
        if (g_renderer) {
            g_renderer->shutdown();
            delete g_renderer;
            g_renderer = nullptr;
        }
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

DWORD WINAPI thread_proc(void* param) {
    HINSTANCE inst = (HINSTANCE)param;
    logf("[thread] card thread started tid=%lu", (unsigned long)::GetCurrentThreadId());

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    if (!::RegisterClassExW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logf("[thread] RegisterClassExW failed err=%lu", ::GetLastError());
    }

    Layout layout = sanitize(g_cfgLayout.get());
    g_desiredShown.store(g_cfgShown.get());

    HWND hwnd = ::CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        kClassName, L"floatcard", WS_POPUP | WS_CAPTION | WS_CLIPCHILDREN,
        layout.x, layout.y, layout.w, layout.h,
        nullptr, nullptr, inst, nullptr);
    if (!hwnd) {
        logf("[thread] CreateWindowExW failed err=%lu", ::GetLastError());
        ::SetEvent(g_readyEvent);
        return 1;
    }
    g_hwnd = hwnd;
    int ncrender = 1;   // DWMNCRP_DISABLED - do not paint the frame
    ::DwmSetWindowAttribute(hwnd, 2 /*DWMWA_NCRENDERING_POLICY*/, &ncrender, sizeof(ncrender));
    int border_none = 0xFFFFFFFE;   // DWMWA_COLOR_NONE
    ::DwmSetWindowAttribute(hwnd, 34 /*DWMWA_BORDER_COLOR*/, &border_none, sizeof(border_none));
    {
        RECT wr{}, cr{}; ::GetWindowRect(hwnd, &wr); ::GetClientRect(hwnd, &cr);
        RECT ef{}; ::DwmGetWindowAttribute(hwnd, 9 /*DWMWA_EXTENDED_FRAME_BOUNDS*/, &ef, sizeof(ef));
        logf("[wnd] window=(%d,%d,%d,%d) client=(%d,%d,%d,%d) extframe=(%d,%d,%d,%d)",
            (int)(wr.right - wr.left), (int)(wr.bottom - wr.top),
            (int)(cr.right - cr.left), (int)(cr.bottom - cr.top),
            (int)(ef.left), (int)(ef.top), (int)(ef.right), (int)(ef.bottom));
    }
    logf("[thread] window created hwnd=%p rect=(%d,%d,%d,%d)", (void*)hwnd,
        layout.x, layout.y, layout.w, layout.h);
    logf("[thread] fb2k main window = %p", (void*)core_api::get_main_window());

    g_renderer = new Renderer();
    if (!g_renderer->init(hwnd)) {
        logf("[thread] renderer init failed, card will stay blank");
        delete g_renderer;
        g_renderer = nullptr;
    } else {
        RECT rc{};
        ::GetClientRect(hwnd, &rc);
        g_renderer->resize((UINT)(rc.right - rc.left), (UINT)(rc.bottom - rc.top),
            ::GetDpiForWindow(hwnd));
        update_window_region(hwnd);
        apply_backdrop(card_alpha());
        ::SetTimer(hwnd, 2, kFrameTickMs, nullptr);
        ::SetTimer(hwnd, 3, 120, nullptr);
    }

    apply_visibility(hwnd, g_desiredShown.load());
    ::SetTimer(hwnd, 1, kWatchdogTickMs, nullptr);
    ::SetEvent(g_readyEvent);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    logf("[thread] card thread exiting");
    return 0;
}

} // namespace

void core_start() {
    if (g_thread) return;
    g_readyEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = ::CreateThread(nullptr, 0, thread_proc, ::GetModuleHandleW(nullptr), 0, &g_tid);
    if (!g_thread) {
        logf("[core] CreateThread failed err=%lu", ::GetLastError());
        return;
    }
    if (::WaitForSingleObject(g_readyEvent, 5000) != WAIT_OBJECT_0) {
        logf("[core] card thread did not become ready in time");
    }
    ::CloseHandle(g_readyEvent);
    g_readyEvent = nullptr;
}

void core_stop() {
    if (!g_thread) return;
    if (g_tid) ::PostThreadMessageW(g_tid, WM_QUIT, 0, 0);
    const DWORD wait = ::WaitForSingleObject(g_thread, 4000);
    if (wait != WAIT_OBJECT_0) {
        logf("[core] card thread did not exit cleanly (wait=%lu)", wait);
    }
    ::CloseHandle(g_thread);
    g_thread = nullptr;
    g_tid = 0;
    g_hwnd = nullptr;
}

void core_show() {
    g_cfgShown.set(true);
    g_desiredShown.store(true);
    if (g_hwnd) ::PostMessageW(g_hwnd, WM_FC_CMD, 1, 0);
}

void core_hide() {
    g_cfgShown.set(false);
    g_desiredShown.store(false);
    if (g_hwnd) ::PostMessageW(g_hwnd, WM_FC_CMD, 2, 0);
}

void core_toggle() {
    if (g_desiredShown.load()) core_hide(); else core_show();
}

bool core_is_shown() { return g_desiredShown.load(); }

int core_fade_delay_ms() { return (int)g_cfgFadeDelay.get(); }

void core_set_fade_delay_ms(int ms) {
    if (ms < 0) ms = 0;
    if (ms > 600000) ms = 600000;
    g_cfgFadeDelay.set(ms);
    core_refresh_card();
}

int core_dim_percent() { return (int)g_cfgDimPercent.get(); }

void core_set_dim_percent(int percent) {
    if (percent < 10) percent = 10;
    if (percent > 100) percent = 100;
    g_cfgDimPercent.set(percent);
    g_last_mouse = 0;
    core_refresh_card();
}

void core_refresh_card() {
    if (!g_hwnd) return;
    g_needs_frame = true;
    ::PostMessageW(g_hwnd, WM_APP + 12, 0, 0);
}

bool core_dock_enabled() { return g_cfgDockOn.get(); }

void core_set_dock_enabled(bool on) {
    g_cfgDockOn.set(on);
    core_refresh_card();
}

int core_dock_side() { return (int)g_cfgDockSide.get(); }

void core_set_dock_side(int side) {
    if (side < 0 || side > 2) side = 0;
    g_cfgDockSide.set(side);
    if (g_hwnd) ::PostMessageW(g_hwnd, WM_APP + 12, 0, 0);
}

void core_reset_layout() {
    Layout def{};   // invalid coords -> default placement is computed on the UI thread
    g_cfgLayout.set(def);
    if (g_hwnd) ::PostMessageW(g_hwnd, WM_FC_CMD, 3, 0);
}

Layout core_get_layout() { return sanitize(g_cfgLayout.get()); }

} // namespace fc
