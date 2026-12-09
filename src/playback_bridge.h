#pragma once
#include "stdafx.h"

namespace fc {

// Snapshot of what foobar2000 is doing, safe to read from the card UI thread.
struct PlaybackSnapshot {
    std::wstring title;
    std::wstring artist;
    bool has_track = false;
    bool playing = false;
    bool paused = false;
    double position = 0.0;   // seconds
    double length = 0.0;     // seconds
    uint32_t stamp = 0;      // bumps whenever the visible text changes
};

// Called from initquit::on_init (main thread) and on_quit.
void bridge_init();
void bridge_shutdown();

// Thread-safe copy for the card UI thread.
void bridge_snapshot(PlaybackSnapshot& out);

// Current cover art bytes for the playing track (empty if none).
// Must be called on the main thread; fills `out` with a copy.
bool bridge_cover_bytes(std::vector<uint8_t>& out, uint32_t& stamp);

// Requests a position refresh; may be scheduled from any thread,
// the actual read happens on the main thread.
void bridge_request_position();

// True once the position request has been processed by the main thread.
uint32_t bridge_position_stamp();

// Transport commands, queued to the main thread; safe from the card UI thread.
void bridge_play_or_pause();
void bridge_next();
void bridge_prev();
void bridge_seek_fraction(double fraction);

// Lyric sources for the playing track (as a native filesystem path and/or an
// embedded tag body). Call from the card UI thread; returns false when the
// track has neither.
bool bridge_lyric_source(std::wstring& native_path, std::wstring& embedded, uint32_t& stamp);

} // namespace fc