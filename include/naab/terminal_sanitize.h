#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace naab {

// Sanitize untrusted text before printing to a terminal (A387).
// Replaces terminal-steering control characters with '?':
//   - ASCII C0 controls (0x00..0x08, 0x0b..0x1f, 0x7f; plus 0x0a '\n' when escape_newlines=true)
//   - UTF-8 C1 controls (U+0080..U+009F: 0xC2 0x80..0x9F)
//   - Unicode BiDi controls:
//       U+061C (0xD8 0x9C)
//       U+200E..U+200F (0xE2 0x80 0x8E..0x8F)
//       U+202A..U+202E (0xE2 0x80 0xAA..0xAE)
//       U+2066..U+2069 (0xE2 0x81 0xA6..0xA9)
// Preserves valid printable UTF-8 (e.g. accented letters, symbols) and tabs.
inline std::string sanitizeTerminalText(std::string_view text, bool escape_newlines = false) {
    std::string out;
    out.reserve(text.size());
    const size_t n = text.size();
    for (size_t i = 0; i < n; ) {
        const unsigned char b0 = static_cast<unsigned char>(text[i]);

        // ASCII C0 / DEL
        if (b0 < 0x20 || b0 == 0x7f) {
            if (b0 == '\t' || (b0 == '\n' && !escape_newlines)) {
                out.push_back(static_cast<char>(b0));
            } else {
                out.push_back('?');
            }
            ++i;
            continue;
        }

        // UTF-8 C1 controls: U+0080..U+009F (0xC2 0x80..0x9F)
        if (b0 == 0xC2 && i + 1 < n) {
            const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
            if (b1 >= 0x80 && b1 <= 0x9F) {
                out.push_back('?');
                i += 2;
                continue;
            }
        }

        // U+061C ARABIC LETTER MARK: 0xD8 0x9C
        if (b0 == 0xD8 && i + 1 < n && static_cast<unsigned char>(text[i + 1]) == 0x9C) {
            out.push_back('?');
            i += 2;
            continue;
        }

        // Unicode BiDi overrides/isolates/marks:
        //   U+200E..U+200F (0xE2 0x80 0x8E..0x8F)
        //   U+202A..U+202E (0xE2 0x80 0xAA..0xAE)
        //   U+2066..U+2069 (0xE2 0x81 0xA6..0xA9)
        if (b0 == 0xE2 && i + 2 < n) {
            const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(text[i + 2]);
            if ((b1 == 0x80 && ((b2 >= 0x8E && b2 <= 0x8F) || (b2 >= 0xAA && b2 <= 0xAE))) ||
                (b1 == 0x81 && (b2 >= 0xA6 && b2 <= 0xA9))) {
                out.push_back('?');
                i += 3;
                continue;
            }
        }

        out.push_back(static_cast<char>(b0));
        ++i;
    }
    return out;
}

}  // namespace naab
