#include <hyperfinder/terminal_text.h>

#include <cstddef>

namespace hyperfinder {
namespace {

// Length of the control character starting at text[i], or 0 when there is
// none: 1 for a C0 control or DEL, 2 for the UTF-8 encoding of a C1 control.
std::size_t controlLength(std::string_view text, std::size_t i, bool keep_tab) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x20) return keep_tab && c == '\t' ? 0 : 1;
    if (c == 0x7F) return 1;
    if (c == 0xC2 && i + 1 < text.size()) {
        const unsigned char next = static_cast<unsigned char>(text[i + 1]);
        if (next >= 0x80 && next <= 0x9F) return 2;
    }
    return 0;
}

}  // namespace

bool containsControlCharacters(std::string_view text, bool keep_tab) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (controlLength(text, i, keep_tab) != 0) return true;
    }
    return false;
}

std::string neutralizeControlCharacters(std::string_view text, bool keep_tab) {
    std::string out(text);
    for (std::size_t i = 0; i < out.size();) {
        const std::size_t length = controlLength(out, i, keep_tab);
        if (length == 0) {
            ++i;
            continue;
        }
        for (std::size_t k = 0; k < length; ++k)
            out[i + k] = '?';
        i += length;
    }
    return out;
}

}  // namespace hyperfinder
