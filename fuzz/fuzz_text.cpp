// Fuzzes the two output encoders: JSON string escaping (--json) and the
// terminal neutraliser. Both see file names and file contents verbatim.
#include <hyperfinder/json.h>
#include <hyperfinder/terminal_text.h>

#include "fuzz_check.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace {

bool isValidUtf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char lead = static_cast<unsigned char>(s[i]);
        std::size_t length = 0;
        unsigned int minimum = 0;
        if (lead < 0x80) {
            ++i;
            continue;
        } else if ((lead & 0xE0) == 0xC0) {
            length = 2;
            minimum = 0x80;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
            minimum = 0x800;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (i + length > s.size()) return false;
        unsigned int code_point = lead & (0xFFu >> (length + 1));
        for (std::size_t k = 1; k < length; ++k) {
            const unsigned char c = static_cast<unsigned char>(s[i + k]);
            if ((c & 0xC0) != 0x80) return false;
            code_point = (code_point << 6) | (c & 0x3Fu);
        }
        if (code_point < minimum || code_point > 0x10FFFF) return false;
        if (code_point >= 0xD800 && code_point <= 0xDFFF) return false;
        i += length;
    }
    return true;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view input(reinterpret_cast<const char*>(data), size);

    // JSON: the body of a string literal must be valid UTF-8, carry no raw
    // control character, and every quote in it must be escaped.
    const std::string escaped = hyperfinder::jsonEscape(input);
    FUZZ_CHECK(isValidUtf8(escaped));
    std::size_t backslashes = 0;
    for (const char c : escaped) {
        FUZZ_CHECK(static_cast<unsigned char>(c) >= 0x20);
        if (c == '"') FUZZ_CHECK(backslashes % 2 == 1);
        backslashes = c == '\\' ? backslashes + 1 : 0;
    }
    FUZZ_CHECK(backslashes % 2 == 0);  // no dangling escape at the end
    // Valid UTF-8 without characters that need escaping is copied verbatim.
    if (isValidUtf8(input) &&
        input.find_first_of(std::string_view("\"\\\0", 3)) == std::string_view::npos) {
        bool has_control = false;
        for (const char c : input)
            has_control = has_control || static_cast<unsigned char>(c) < 0x20;
        if (!has_control) FUZZ_CHECK(escaped == input);
    }

    // Terminal text: length-preserving, inert afterwards, and the identity on
    // text that was already safe.
    for (const bool keep_tab : {false, true}) {
        const std::string safe = hyperfinder::neutralizeControlCharacters(input, keep_tab);
        FUZZ_CHECK(safe.size() == input.size());
        FUZZ_CHECK(!hyperfinder::containsControlCharacters(safe, keep_tab));
        if (!hyperfinder::containsControlCharacters(input, keep_tab)) FUZZ_CHECK(safe == input);
    }
    return 0;
}
