#pragma once
#include "stdafx.h"

namespace fc {

// One line of lyrics. `translation` stays empty unless the source pairs a
// translated line with the original (same timestamp, or an untimed follow-up).
struct LyricWord {
    double time = 0.0;      // when this fragment starts being sung
    std::wstring text;      // may be a single character or a whole word
};

struct LyricLine {
    double time = 0.0;
    std::wstring text;
    std::wstring translation;
    // Enhanced LRC ("<mm:ss.xx>") gives per-fragment timings; empty for plain LRC.
    std::vector<LyricWord> words;
};

struct LyricDoc {
    std::vector<LyricLine> lines;   // sorted by time
    bool has_translation = false;
    bool empty() const { return lines.empty(); }
};

// Decodes UTF-8 / UTF-16 (BOM aware) bytes into a wide string.
std::wstring decode_text_bytes(const std::vector<uint8_t>& bytes);

// Parses LRC text. Plain (untimed) text is accepted as a single untimed block:
// every non-empty line becomes a line at time 0.
bool parse_lyrics(const std::wstring& text, LyricDoc& out);

// Reads "<basename>.lrc" next to the media file. Returns false when missing.
bool load_sidecar_lrc(const std::wstring& media_path, std::wstring& text_out);

// Index of the line that should be shown at `position`, or -1 before the first.
int lyric_index_at(const LyricDoc& doc, double position);

// How much of line `idx` has been sung at `position`, 0..1. Uses enhanced-LRC
// fragment timings when available, otherwise spreads the line over its span.
float line_progress(const LyricDoc& doc, int idx, double position);

} // namespace fc