#pragma once
#include "stdafx.h"

// The card window lives on its own UI thread so that the host's window
// management (minimize / hide of its own top-level windows) cannot take it down.
namespace fc {

struct Layout {
    int32_t valid = 0;   // 0 = never saved, use the default placement
    int32_t x = -1;
    int32_t y = -1;
    int32_t w = 640;
    int32_t h = 208;
};

// --- lifecycle (main thread) ---
void core_start();
void core_stop();

// --- commands (main thread) ---
void core_show();
void core_hide();
void core_toggle();
bool core_is_shown();
void core_reset_layout();

// --- geometry (any thread) ---
Layout core_get_layout();

// --- preferences (main thread) ---
int  core_fade_delay_ms();
void core_set_fade_delay_ms(int ms);
int  core_dim_percent();
void core_set_dim_percent(int percent);
bool core_dock_enabled();
void core_set_dock_enabled(bool on);
int  core_dock_side();          // 0 = right edge, 1 = left edge, 2 = nearest edge
void core_set_dock_side(int side);
void core_refresh_card();
void open_prefs_page();

} // namespace fc