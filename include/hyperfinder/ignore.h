#ifndef HYPERFINDER_IGNORE_H
#define HYPERFINDER_IGNORE_H

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace hyperfinder {

// Git's wildmatch with WM_PATHNAME semantics, the matcher behind .gitignore:
//
//   *      any run of characters except '/'
//   ?      one character except '/'
//   [...]  a class: ranges (a-z), negation ([!a] or [^a]), escapes, and the
//          POSIX names [:alpha:], [:digit:], [:alnum:], [:upper:], [:lower:],
//          [:space:], [:punct:], [:xdigit:]
//   **     between slashes, or at either end, zero or more whole directories
//   \x     the character x, literally
//
// `case_insensitive` folds ASCII only, like the rest of hyperfinder. The
// implementation follows git's own (including its early-abort codes), so a
// pathological pattern cannot cause exponential backtracking.
bool wildmatch(std::string_view pattern, std::string_view text, bool case_insensitive = false);

// A wildmatch pattern compiled once and matched many times, in time
// proportional to pattern length x text length whatever the pattern: the
// pattern becomes a token list and the text is swept once per token, keeping
// the set of positions reachable so far. A recursive backtracking matcher -
// git's own included - can be driven into exponential work by a crafted
// pattern; this one cannot, which matters because .gitignore files come from
// the repository being searched.
class WildPattern {
public:
    WildPattern() = default;
    explicit WildPattern(std::string_view pattern);

    bool matches(std::string_view text, bool case_insensitive) const;

private:
    enum class Kind : unsigned char {
        Literal,  // one byte, compared with optional ASCII folding
        AnyOne,   // '?': one byte other than '/'
        Class,    // '[...]': one byte other than '/', in the set
        Star,     // '*': any run of bytes other than '/'
        StarAny,  // '**' at a component boundary: any run of bytes
        Dirs,     // '**/' at a component boundary: nothing, or anything ending in '/'
        Never,    // an unterminated class or a trailing backslash: matches nothing
    };

    struct Token {
        Kind kind;
        unsigned char byte;  // Literal only
        std::size_t offset;  // Class only: index of its '[' in pattern_
    };

    std::string pattern_;
    std::vector<Token> tokens_;
};

namespace detail {

// The recursive port of git's dowild() that WildPattern replaced. It is kept
// only as the reference the linear matcher is differentially tested against:
// on hostile patterns it takes exponential time.
bool wildmatchBacktracking(std::string_view pattern, std::string_view text, bool case_insensitive);

}  // namespace detail

// The rules of one ignore file (.gitignore, .git/info/exclude), parsed once.
class IgnoreRules {
public:
    // The verdict of one file's rules on one path.
    enum class Verdict {
        None,     // no rule in this file mentions the path
        Ignore,   // the last matching rule ignores it
        Include,  // the last matching rule is a negation ("!pattern")
    };

    // Parses the text of an ignore file with the gitignore syntax: blank lines
    // and "#" comments are skipped, trailing spaces are dropped unless escaped,
    // "!" negates, a trailing "/" restricts the rule to directories, and a
    // slash anywhere else anchors it to the file's own directory. CRLF line
    // endings are accepted.
    static IgnoreRules parse(std::string_view text, bool case_insensitive);

    // `relative_path` is the entry's path below the ignore file's directory,
    // with '/' separators; `name` is its last component.
    Verdict match(std::string_view relative_path, std::string_view name, bool is_directory) const;

    bool empty() const noexcept { return rules_.empty(); }

    std::size_t size() const noexcept { return rules_.size(); }

private:
    struct Rule {
        WildPattern pattern;
        bool negated = false;
        bool directory_only = false;
        bool anchored = false;  // matched against the relative path, not the name
    };

    std::vector<Rule> rules_;
    bool case_insensitive_ = false;
};

// One ignore file in effect for a directory and everything below it, linked to
// the files of its ancestors. Immutable once built, so worker threads share a
// chain through shared_ptr without locking.
struct IgnoreLevel {
    // The prefix stripped from an entry's path to make it relative to the
    // rules: the directory holding the ignore file, as a UTF-8 path ending in
    // a separator, in the same spelling the searcher uses for entry paths.
    std::string base;
    // Prepended after stripping `base`, with '/' separators. Empty for an
    // ignore file inside the search tree. For one ABOVE the search root (the
    // repository's top-level .gitignore when the search starts in a
    // subdirectory), `base` is the search root and this is the path from the
    // ignore file's directory down to it, e.g. "src/app/".
    std::string virtual_prefix;
    IgnoreRules rules;
    std::shared_ptr<const IgnoreLevel> parent;
};

using IgnoreChain = std::shared_ptr<const IgnoreLevel>;

// Git's precedence: the deepest file with an opinion decides, and within a
// file the last matching rule wins. `full_path` must start with each level's
// `base`; a level it does not start with is skipped.
bool isIgnored(const IgnoreLevel* level, std::string_view full_path, std::string_view name,
               bool is_directory);

}  // namespace hyperfinder

#endif  // HYPERFINDER_IGNORE_H
