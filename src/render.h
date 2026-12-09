#pragma once
#include "stdafx.h"
#include "card_button_layout.h"

#include <d2d1_1.h>
#include <dwrite.h>

namespace fc {

// Everything the renderer needs to draw one frame. Filled by the UI thread.
struct CardVisual {
    std::wstring title;
    std::wstring artist;
    // Previous track text, still fading out while the new one fades in.
    std::wstring prev_title;
    std::wstring prev_artist;
    float text_t = 1.0f;         // 0 = old text only, 0.5 = empty, 1 = new text only
    std::wstring time_text;      // "1:23 / 4:05"
    std::wstring empty_text;     // shown when nothing is playing
    // Lyric line above the controls; `lyric2` stays empty unless the source
    // pairs a translation with the original line.
    std::wstring lyric1, lyric2;
    std::wstring prev_lyric1, prev_lyric2;
    float lyric_t = 1.0f;
    float lyric_progress = 1.0f;   // 0..1 of the current line already sung
    bool has_lyrics = false;

    double progress = 0.0;       // 0..1
    bool has_progress = false;
    bool has_track = false;
    bool playing = false;
    bool paused = false;

    float opacity = 1.0f;        // whole-card fade (0 = faint, 1 = bright)
    float hover = 0.0f;          // 0..1 controls visibility
    float cover_alpha = 1.0f;    // cross-fade of the incoming cover
    float offset_x = 0.0f;       // whole-card horizontal shift in DIP (edge docking)
    float dock_glow = 0.0f;      // 0..1: soft halo around the cover while tucked away
    float dock_t = 0.0f;         // 0..1: 0 = fully out on screen, 1 = fully tucked
    float dock_dim = 1.0f;       // cover opacity while tucked
    float body_alpha = 1.0f;     // 1 = whole card, 0 = only the cover is left

    int hot_button = -1;         // -1 none, 0 prev, 1 play/pause, 2 next, 3 output
    bool hot_progress = false;
    bool seeking = false;
    bool cover_hot = false;      // pointer over the album art: click opens NeoESLyric fullscreen lyrics

    bool dark_tint = true;       // glass base: dark or light
    D2D1_COLOR_F accent = {0.42f, 0.55f, 0.72f, 1.0f};   // vibrant colour from the cover
    float phase = 0.0f;          // 0..1 specular animation phase

    bool has_cover = false;
};

class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    bool init(HWND hwnd);
    void shutdown();

    void resize(UINT pixel_w, UINT pixel_h, UINT dpi);

    // slot 0 = current track art, slot 1 = incoming art that cross-fades in.
    void set_cover(int slot, const void* bgra, UINT w, UINT h);
    void clear_cover(int slot);
    // Moves the incoming art to the outgoing slot so slot 0 is always the one fading out.
    void promote_cover();

    bool frame(const CardVisual& visual);

    // Native acrylic blur behind the card; tint colour + alpha (alpha follows the fade).
    void set_backdrop(bool acrylic_on, D2D1_COLOR_F tint, float alpha);
    bool backdrop_ok() const;

    // Hit-testing geometry in DIPs (kept in sync with drawing).
    struct Layout {
        float w = 640.0f, h = 208.0f, pad = 20.0f;
        float cover_x = 20.0f, cover_y = 20.0f, cover_size = 168.0f;
        float text_x = 208.0f, right = 620.0f;
        float title_y = 20.0f, title_h = 34.0f;
        float artist_y = 58.0f, artist_h = 20.0f;
        float button_cy = 146.0f, button_r = 16.0f, button_gap = 54.0f;
        float button_start_x = 333.0f;
        // Region between the artist line and the control row, for lyrics.
        float lyric_y = 82.0f, lyric_h = 40.0f;
        float bar_y = 184.0f, bar_h = 4.0f, bar_left = 208.0f, bar_right = 532.0f;
        float time_x = 536.0f;

        float button_cx(int index) const {
            return button_start_x + (float)index * button_gap;
        }
    };
    static Layout compute_layout(float w, float h);

private:
    void draw_scene(const CardVisual& v, const Layout& L);
    void draw_glass(const CardVisual& v, const Layout& L);
    void draw_cover(const CardVisual& v, const Layout& L);
    void draw_dock_glow(const CardVisual& v, const Layout& L);
    void draw_texts(const CardVisual& v, const Layout& L);
    void draw_lyrics(const CardVisual& v, const Layout& L);
    void draw_progress(const CardVisual& v, const Layout& L);
    void draw_buttons(const CardVisual& v, const Layout& L);

    struct Impl;
    Impl* m_impl = nullptr;
    HWND m_hwnd = nullptr;
};

} // namespace fc
