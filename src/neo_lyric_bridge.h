#pragma once
#include "stdafx.h"

namespace fc::neo_lyrics {

// Safe from the card UI thread. The host SDK work is queued on foobar2000's main thread.
void ensure_fullscreen();

// These two functions are called only from a callback already running on the host main thread.
void before_play_on_main_thread();
void before_pause_on_main_thread();

} // namespace fc::neo_lyrics
