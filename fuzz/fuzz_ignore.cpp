// Fuzzes git's wildmatch port and the .gitignore parser, which read
// repository content - untrusted input for anyone searching a cloned tree.
//
// Input layout: <flags byte> <pattern> '\n' <path> '\n' <.gitignore body>.
// Bit 0 of the flags byte selects case folding.
#include <hyperfinder/ignore.h>

#include "fuzz_check.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

using hyperfinder::IgnoreRules;
using hyperfinder::wildmatch;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) return 0;
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    const bool fold = (static_cast<unsigned char>(input[0]) & 1u) != 0;
    const std::string_view rest = input.substr(1);

    const std::size_t first = rest.find('\n');
    const std::string_view pattern = rest.substr(0, first);
    const std::string_view after =
        first == std::string_view::npos ? std::string_view() : rest.substr(first + 1);
    const std::size_t second = after.find('\n');
    const std::string_view path = after.substr(0, second);
    const std::string_view body =
        second == std::string_view::npos ? std::string_view() : after.substr(second + 1);

    // Paths and patterns never contain NUL (the file system forbids it, and a
    // NUL in a .gitignore line ends the C string git itself would see).
    if (pattern.find('\0') != std::string_view::npos || path.find('\0') != std::string_view::npos)
        return 0;

    const bool matched = wildmatch(pattern, path, fold);

    // Without special characters a pattern is a literal.
    if (pattern.find_first_of("*?[\\") == std::string_view::npos && !fold)
        FUZZ_CHECK(matched == (pattern == path));

    // Folding never loses a case-sensitive match. Bracket expressions are
    // excluded: a negated class such as [!a] matches "A" only when case
    // matters, in git as here.
    if (matched && !fold && pattern.find('[') == std::string_view::npos)
        FUZZ_CHECK(wildmatch(pattern, path, true));

    // A lone "**" matches every path.
    FUZZ_CHECK(wildmatch("**", path, fold));

    // The linear matcher must agree with the backtracking port of git's
    // algorithm it replaced. The reference is exponential on hostile input,
    // so the comparison is limited to inputs it handles quickly.
    std::size_t stars = 0;
    for (const char c : pattern)
        stars += c == '*' ? 1 : 0;
    if (stars <= 4 && pattern.size() <= 24 && path.size() <= 32)
        FUZZ_CHECK(matched == hyperfinder::detail::wildmatchBacktracking(pattern, path, fold));

    // The parser and the verdicts must be total on any file content.
    const IgnoreRules rules = IgnoreRules::parse(body, fold);
    const std::size_t slash = path.rfind('/');
    const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const IgnoreRules::Verdict as_file = rules.match(path, name, false);
    const IgnoreRules::Verdict as_dir = rules.match(path, name, true);
    // A rule set without directory-only rules cannot tell the two apart.
    if (body.find('/') == std::string_view::npos) FUZZ_CHECK(as_file == as_dir);
    return 0;
}
