// foo_floatcard - floating glass music card for foobar2000 x64
// Shared precompiled-ish header. No ATL / WTL are available on this machine,
// so everything is plain Win32 + Direct2D/DirectComposition + foobar2000 SDK.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")

#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <atomic>
#include <cmath>
#include <cstdint>

#include <SDK/foobar2000.h>
#include <SDK/componentversion.h>
#include <SDK/coreversion.h>
#include <SDK/console.h>
#include <SDK/cfg_var.h>
#include <SDK/filesystem.h>
#include <SDK/initquit.h>
#include <SDK/menu.h>
#include <SDK/play_callback.h>
#include <SDK/playback_control.h>
#include <SDK/metadb.h>
#include <SDK/album_art.h>
#include <SDK/main_thread_callback.h>
#include <SDK/threadsLite.h>
#include <SDK/titleformat.h>
#include <SDK/preferences_page.h>