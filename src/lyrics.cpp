#include "lyrics.h"
#include "fc_log.h"

#include <algorithm>
#include <cwctype>

namespace fc {

std::wstring decode_text_bytes(const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return std::wstring();
    const uint8_t* p = bytes.data();
    const size_t n = bytes.size();

    // BOM sniffing first.
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        const int len = ::MultiByteToWideChar(CP_UTF8, 0, (const char*)p + 3, (int)(n - 3), nullptr, 0);
        if (len > 0) {
            std::wstring out((size_t)len, L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, (const char*)p + 3, (int)(n - 3), &out[0], len);
            return out;
        }
        return std::wstring();
    }
    if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
        const size_t chars = (n - 2) / 2;
        std::wstring out(chars, L'\0');
        if (chars) memcpy(&out[0], p + 2, chars * 2);
        return out;
    }
    if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
        const size_t chars = (n - 2) / 2;
        std::wstring out(chars, L'\0');
        for (size_t i = 0; i < chars; ++i) out[i] = (wchar_t)((p[2 + i * 2] << 8) | p[3 + i * 2]);
        return out;
    }

    // No BOM: try UTF-8 strictly, then fall back to the ANSI code page.
    const int len = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)p, (int)n, nullptr, 0);
    if (len > 0) {
        std::wstring out((size_t)len, L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, (const char*)p, (int)n, &out[0], len);
        return out;
    }
    const int len_a = ::MultiByteToWideChar(CP_ACP, 0, (const char*)p, (int)n, nullptr, 0);
    if (len_a <= 0) return std::wstring();
    std::wstring out((size_t)len_a, L'\0');
    ::MultiByteToWideChar(CP_ACP, 0, (const char*)p, (int)n, &out[0], len_a);
    return out;
}

namespace {

std::vector<std::wstring> split_lines(const std::wstring& text) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : text) {
        if (c == L'\r') continue;
        if (c == L'\n') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

std::wstring trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace((wint_t)s[a])) ++a;
    while (b > a && iswspace((wint_t)s[b - 1])) --b;
    return s.substr(a, b - a);
}

// Parses one "[mm:ss.xx]" / "[mm:ss:xx]" tag; advances `pos` past it.
bool parse_stamp(const std::wstring& s, size_t& pos, double& seconds) {
    if (pos >= s.size() || s[pos] != L'[') return false;
    size_t end = s.find(L']', pos);
    if (end == std::wstring::npos) return false;

    std::wstring body = s.substr(pos + 1, end - pos - 1);
    pos = end + 1;

    // [offset:+-123] and [ti:...] style tags are not timestamps.
    const size_t colon = body.find(L':');
    if (colon == std::wstring::npos) return false;
    const std::wstring head = body.substr(0, colon);
    if (head.empty()) return false;
    for (wchar_t c : head) {
        if (!iswdigit((wint_t)c)) return false;
    }

    const std::wstring rest = body.substr(colon + 1);
    const size_t dot = rest.find_first_of(L".:");
    double sec = 0.0;
    double frac = 0.0;
    if (dot == std::wstring::npos) {
        sec = wcstod(rest.c_str(), nullptr);
    } else {
        sec = wcstod(rest.substr(0, dot).c_str(), nullptr);
        std::wstring frac_s = rest.substr(dot + 1);
        // "5" -> 0.5s, "50" -> 0.5s, "500" -> 0.5s
        while (frac_s.size() < 3) frac_s.push_back(L'0');
        frac = wcstod(frac_s.c_str(), nullptr) / 1000.0;
    }
    seconds = wcstod(head.c_str(), nullptr) * 60.0 + sec + frac;
    return true;
}

// "mm:ss.xx" / "mm:ss:xx" body (the part inside a tag) -> seconds.
double clock_to_seconds(const std::wstring& body) {
    const size_t colon = body.find(L':');
    if (colon == std::wstring::npos) return 0.0;
    const std::wstring head = body.substr(0, colon);
    if (head.empty()) return 0.0;
    for (wchar_t c : head) {
        if (!iswdigit((wint_t)c)) return 0.0;
    }
    const std::wstring rest = body.substr(colon + 1);
    const size_t dot = rest.find_first_of(L".:");
    double sec = 0.0;
    double frac = 0.0;
    if (dot == std::wstring::npos) {
        sec = wcstod(rest.c_str(), nullptr);
    } else {
        sec = wcstod(rest.substr(0, dot).c_str(), nullptr);
        std::wstring frac_s = rest.substr(dot + 1);
        while (frac_s.size() < 3) frac_s.push_back(L'0');
        frac = wcstod(frac_s.c_str(), nullptr) / 1000.0;
    }
    return wcstod(head.c_str(), nullptr) * 60.0 + sec + frac;
}

// Parses one enhanced-LRC "<mm:ss.xx>" word tag; advances `pos` past it.
bool parse_word_stamp(const std::wstring& s, size_t& pos, double& seconds) {
    if (pos >= s.size() || s[pos] != L'<') return false;
    const size_t end = s.find(L'>', pos);
    if (end == std::wstring::npos) return false;
    const std::wstring body = s.substr(pos + 1, end - pos - 1);
    if (body.find(L':') == std::wstring::npos) return false;
    seconds = clock_to_seconds(body);
    pos = end + 1;
    return true;
}

// Splits "word<mm:ss.xx>word..." into plain text plus per-fragment timings.
void split_words(const std::wstring& content, double base, double shift, std::wstring& plain,
                 std::vector<LyricWord>& words) {
    plain.clear();
    words.clear();
    size_t i = 0;
    double when = base;
    std::wstring buf;
    auto flush = [&]() {
        if (buf.empty()) return;
        LyricWord w;
        w.time = when + shift;
        w.text = buf;
        words.push_back(w);
        plain += buf;
        buf.clear();
    };
    while (i < content.size()) {
        if (content[i] == L'<') {
            size_t p = i;
            double t = 0.0;
            if (parse_word_stamp(content, p, t)) {
                flush();
                when = t;
                i = p;
                continue;
            }
        }
        buf.push_back(content[i]);
        ++i;
    }
    flush();
}

} // namespace

bool parse_lyrics(const std::wstring& text, LyricDoc& out) {
    out.lines.clear();
    out.has_translation = false;
    if (text.empty()) return false;

    const auto raw = split_lines(text);
    double offset_ms = 0.0;

    // Metadata pass: [offset:...] shifts every timestamp.
    for (const auto& line : raw) {
        const std::wstring t = trim(line);
        if (t.size() > 9 && (t.compare(0, 8, L"[offset:") == 0)) {
            const size_t close = t.find(L']');
            if (close != std::wstring::npos) {
                offset_ms = wcstod(t.substr(8, close - 8).c_str(), nullptr);
            }
        }
    }

    struct Pending {
        double time;
        std::wstring text;
        std::wstring translation;
        std::vector<LyricWord> words;
    };
    std::vector<Pending> pending;

    for (const auto& line : raw) {
        std::wstring body = trim(line);
        if (body.empty()) continue;

        // Collect every leading timestamp of this line.
        std::vector<double> stamps;
        std::wstring rest = body;
        size_t pos = 0;
        double sec = 0.0;
        while (parse_stamp(rest, pos, sec)) stamps.push_back(sec);

        std::wstring content = trim(rest.substr((std::min)(pos, rest.size())));
        if (stamps.empty()) {
            // Untimed text right after a timed line is its translation.
            if (!pending.empty() && pending.back().translation.empty()) {
                pending.back().translation = content;
                out.has_translation = true;
            }
            continue;
        }
        if (content.empty()) continue;   // timestamp-only line

        std::wstring plain;
        std::vector<LyricWord> words;
        split_words(content, stamps.front(), offset_ms / 1000.0, plain, words);
        // A single fragment carries no extra timing information.
        if (words.size() < 2) words.clear();

        for (double s : stamps) {
            Pending p;
            p.time = s + offset_ms / 1000.0;
            p.text = plain.empty() ? content : plain;
            p.words = words;
            pending.push_back(p);
        }
    }

    std::sort(pending.begin(), pending.end(),
              [](const Pending& a, const Pending& b) { return a.time < b.time; });

    // Merge duplicate timestamps; when a line already carries an untimed
    // translation, a second timed line at the same moment is another translation.
    for (auto& p : pending) {
        if (!out.lines.empty() && fabs(out.lines.back().time - p.time) < 0.001) {
            LyricLine& back = out.lines.back();
            if (!p.translation.empty() && back.translation.empty()) {
                back.translation = p.translation;
            } else if (back.translation.empty()) {
                back.translation = p.text;
            } else {
                back.translation += L" / " + p.text;
            }
            out.has_translation = true;
            continue;
        }
        LyricLine l;
        l.time = p.time;
        l.text = p.text;
        l.translation = p.translation;
        l.words = p.words;
        if (!l.translation.empty()) out.has_translation = true;
        out.lines.push_back(l);
    }
    // Plain (non-LRC) lyrics: keep them as one untimed block so the card still
    // has something to show; the first line is used.
    if (out.lines.empty()) {
        for (const auto& line : raw) {
            const std::wstring t = trim(line);
            if (t.empty()) continue;
            if (t.front() == L'[' && t.find(L']') != std::wstring::npos) continue;
            LyricLine l;
            l.time = 0.0;
            l.text = t;
            out.lines.push_back(l);
        }
    }

    logf("[lyrics] parsed %u lines (translation=%d)", (unsigned)out.lines.size(),
         out.has_translation ? 1 : 0);
    return !out.lines.empty();
}

bool load_sidecar_lrc(const std::wstring& media_path, std::wstring& text_out) {
    text_out.clear();
    if (media_path.empty()) return false;

    // Replace the extension with .lrc / .LRC / .Lrc
    const size_t dot = media_path.find_last_of(L'.');
    const size_t sep = media_path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (sep != std::wstring::npos && dot < sep)) return false;
    const std::wstring base = media_path.substr(0, dot);
    const wchar_t* exts[] = {L".lrc", L".LRC", L".Lrc"};
    for (const wchar_t* ext : exts) {
        const std::wstring path = base + ext;
        HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER size{};
        std::vector<uint8_t> bytes;
        if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < 4 * 1024 * 1024) {
            bytes.resize((size_t)size.QuadPart);
            DWORD read = 0;
            if (!::ReadFile(h, bytes.data(), (DWORD)bytes.size(), &read, nullptr)) bytes.clear();
            else bytes.resize(read);
        }
        ::CloseHandle(h);
        if (bytes.empty()) continue;
        text_out = decode_text_bytes(bytes);
        if (!text_out.empty()) {
            logf("[lyrics] sidecar %s", narrow(path.c_str()).c_str());
            return true;
        }
    }
    return false;
}

int lyric_index_at(const LyricDoc& doc, double position) {
    if (doc.lines.empty()) return -1;
    if (position < doc.lines.front().time) return -1;
    size_t lo = 0, hi = doc.lines.size();
    while (lo + 1 < hi) {
        const size_t mid = (lo + hi) / 2;
        if (doc.lines[mid].time <= position) lo = mid; else hi = mid;
    }
    return (int)lo;
}

float line_progress(const LyricDoc& doc, int idx, double position) {
    if (idx < 0 || (size_t)idx >= doc.lines.size()) return 1.0f;
    const LyricLine& line = doc.lines[(size_t)idx];
    const bool has_next = (size_t)idx + 1 < doc.lines.size();
    const double end = has_next ? doc.lines[(size_t)idx + 1].time : line.time + 8.0;
    const double span = (end > line.time) ? (end - line.time) : 1.0;

    if (line.words.size() >= 2) {
        size_t total = 0;
        for (const auto& w : line.words) total += w.text.size();
        if (total == 0) return 1.0f;
        double lit = 0.0;
        for (size_t i = 0; i < line.words.size(); ++i) {
            const double t0 = line.words[i].time;
            const double t1 = (i + 1 < line.words.size()) ? line.words[i + 1].time : end;
            const double len = (double)line.words[i].text.size();
            if (position >= t1 || len <= 0.0) {
                lit += len;
                continue;
            }
            if (position <= t0) break;
            const double f = (position - t0) / ((t1 > t0) ? (t1 - t0) : 1e-6);
            lit += len * (f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f));
            break;
        }
        const double frac = lit / (double)total;
        return (float)(frac < 0.0 ? 0.0 : (frac > 1.0 ? 1.0 : frac));
    }

    if (position <= line.time) return 0.0f;
    const double frac = (position - line.time) / span;
    return (float)(frac > 1.0 ? 1.0 : frac);
}

} // namespace fc