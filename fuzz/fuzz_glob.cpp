// Fuzzes the --glob / --exclude matcher and the extension filter.
//
// Input layout: <pattern> '\n' <name>.
#include <hyperfinder/match.h>

#include "fuzz_check.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    const std::size_t split = input.find('\n');
    const std::string_view pattern = input.substr(0, split);
    const std::string_view name =
        split == std::string_view::npos ? std::string_view() : input.substr(split + 1);

    const bool matched = hyperfinder::globMatch(pattern, name);

    // A pattern without wildcards is a literal: it matches exactly its own
    // bytes, malformed UTF-8 included.
    if (pattern.find_first_of("*?") == std::string_view::npos)
        FUZZ_CHECK(matched == (pattern == name));

    // "*" matches every name, and every name matches itself as a pattern
    // when it has no wildcard characters of its own.
    FUZZ_CHECK(hyperfinder::globMatch("*", name));
    if (name.find_first_of("*?") == std::string_view::npos)
        FUZZ_CHECK(hyperfinder::globMatch(name, name));

    // Adding a trailing "*" can only widen a match.
    if (matched) FUZZ_CHECK(hyperfinder::globMatch(std::string(pattern) + "*", name));

    // The extension filter must be total and agree with its own rule: a name
    // matches the normalised form of its last extension.
    const std::size_t dot = name.rfind('.');
    if (dot != std::string_view::npos && dot != 0 && dot + 1 < name.size()) {
        const std::string extension = hyperfinder::normalizeExtension(name.substr(dot));
        FUZZ_CHECK(hyperfinder::matchesExtension(name, {extension}));
    }
    return 0;
}
