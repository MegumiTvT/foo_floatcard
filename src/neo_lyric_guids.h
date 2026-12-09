#pragma once

#include <windows.h>

namespace fc::neo_lyrics {

// Stable public mainmenu_commands contracts from NeoESLyric CARD_ROUND1_NEO.
inline constexpr char kDesktopStatusGuidText[] = "{9b764ad1-d64b-411d-9d17-6adbaa002b01}";
inline constexpr char kFullscreenGuidText[] = "{9b764ad1-d64b-411d-9d17-6adbaa002b05}";
inline constexpr char kEnsureDesktopOpenGuidText[] = "{9b764ad1-d64b-411d-9d17-6adbaa002b06}";
inline constexpr char kEnsureDesktopClosedGuidText[] = "{9b764ad1-d64b-411d-9d17-6adbaa002b07}";

inline constexpr GUID kDesktopStatusGuid =
    {0x9b764ad1, 0xd64b, 0x411d, {0x9d, 0x17, 0x6a, 0xdb, 0xaa, 0x00, 0x2b, 0x01}};
inline constexpr GUID kFullscreenGuid =
    {0x9b764ad1, 0xd64b, 0x411d, {0x9d, 0x17, 0x6a, 0xdb, 0xaa, 0x00, 0x2b, 0x05}};
inline constexpr GUID kEnsureDesktopOpenGuid =
    {0x9b764ad1, 0xd64b, 0x411d, {0x9d, 0x17, 0x6a, 0xdb, 0xaa, 0x00, 0x2b, 0x06}};
inline constexpr GUID kEnsureDesktopClosedGuid =
    {0x9b764ad1, 0xd64b, 0x411d, {0x9d, 0x17, 0x6a, 0xdb, 0xaa, 0x00, 0x2b, 0x07}};

} // namespace fc::neo_lyrics
