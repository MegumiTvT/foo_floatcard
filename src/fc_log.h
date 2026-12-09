#pragma once
#include "stdafx.h"

// Lightweight diagnostics: every important step is logged to a file inside the
// profile folder (profile\floatcard.log) and mirrored to the foobar2000 console.
namespace fc {

void log_init();
void logf(const char* fmt, ...);
void logw(const wchar_t* text);

// UTF-8 <-> UTF-16 helpers (pfc based).
std::wstring widen(const char* utf8);
std::string narrow(const wchar_t* wide);

} // namespace fc