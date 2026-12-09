#pragma once
#include "stdafx.h"

namespace fc {

inline constexpr UINT WM_FC_OUTPUT_MENU_READY = WM_APP + 0x3A4;

void out_switch_start();
void out_switch_stop();
void out_switch_request_menu(HWND owner, const RECT& buttonAnchor);
bool out_switch_handle_menu_message(HWND owner, UINT message, LPARAM payload);

} // namespace fc
