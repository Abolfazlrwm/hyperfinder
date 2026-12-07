#include <hyperfinder/ignore.h>

#include <cstring>
#include <string>
#include <string_view>

namespace hyperfinder {
namespace {

// Result codes of git's dowild(). The two abort codes let a failing branch
// tell its callers that no later starting point can succeed either, which is
// what keeps "a*a*a*a*a*b"-style patterns linear instead of exponential.
enum WildResult { kMatch = 0, kNoMatch = 1, kAbortAll = -1, kAbortToStarStar = -2 };

using uchar = unsigned char;

bool isUpper(uchar c) {
    return c >= 'A' && c <= 'Z';
}

bool isLower(uchar c) {
    return c >= 'a' && c <= 'z';
}

uchar toLower(uchar c) {
    return isUpper(c) ? static_cast<uchar>(c - 'A' + 'a') : c;
}

uchar toUpper(uchar c) {
    return isLower(c) ? static_cast<uchar>(c - 'a' + 'A') : c;
}

bool isGlobSpecial(uchar c) {
    return c == '*' || c == '?' || c == '[' || c == '\\';
}

bool inNamedClass(const char* name, std::size_t length, uchar c) {
    const std::string_view cls(name, length);
    if (cls == "alpha") return isUpper(c) || isLower(c);
    if (cls == "digit") return c >= '0' && c <= '9';
    if (cls == "alnum") return isUpper(c) || isLower(c) || (c >= '0' && c <= '9');
    if (cls == "upper") return isUpper(c);
    if (cls == "lower") return isLower(c);
    if (cls == "space") return c == ' ' || (c >= '\t' && c <= '\r');
    if (cls == "punct") return c > 0x20 && c < 0x7F && !inNamedClass("alnum", 5, c);
    if (cls == "xdigit")
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (cls == "blank") return c == ' ' || c == '\t';
    if (cls == "cntrl") return c < 0x20 || c == 0x7F;
    if (cls == "graph") return c > 0x20 && c < 0x7F;
    if (cls == "print") return c >= 0x20 && c < 0x7F;
    return false;
}

// A port of dowild() from git's wildmatch.c with WM_PATHNAME always on. Both
// strings are NUL-terminated (file names cannot contain NUL).
int doWild(const uchar* p, const uchar* text, bool fold) {
    const uchar* const pattern = p;
    for (uchar p_ch; (p_ch = *p) != '\0'; ++text, ++p) {
        uchar t_ch = *text;
        if (t_ch == '\0' && p_ch != '*') return kAbortAll;
        if (fold) {
            t_ch = toLower(t_ch);
            p_ch = toLower(p_ch);
        }
        switch (p_ch) {
            case '\\':
                // Literal match with the next character; "default" handles a
                // trailing backslash (p[1] == '\0') as a mismatch.
                p_ch = *++p;
                if (fold) p_ch = toLower(p_ch);
                if (t_ch != p_ch) return kNoMatch;
                continue;

            default:
                if (t_ch != p_ch) return kNoMatch;
                continue;

            case '?':
                if (t_ch == '/') return kNoMatch;
                continue;

            case '*': {
                bool match_slash = false;
                if (*++p == '*') {
                    const uchar* prev_p = p - 2;
                    while (*++p == '*') {
                    }
                    if ((prev_p < pattern || *prev_p == '/') &&
                        (*p == '\0' || *p == '/' || (p[0] == '\\' && p[1] == '/'))) {
                        // "**/" may match no directory at all: try the rest of
                        // the pattern right here first.
                        if (p[0] == '/' && doWild(p + 1, text, fold) == kMatch) return kMatch;
                        match_slash = true;
                    } else {
                        match_slash = false;  // "**" inside a component is "*"
                    }
                }
                if (*p == '\0') {
                    // A trailing "**" matches everything; a trailing "*" only
                    // what is left of the current component.
                    if (!match_slash &&
                        std::strchr(reinterpret_cast<const char*>(text), '/') != nullptr)
                        return kNoMatch;
                    return kMatch;
                }
                if (!match_slash && *p == '/') {
                    // One star followed by a slash matches exactly the rest of
                    // the current component.
                    const char* slash = std::strchr(reinterpret_cast<const char*>(text), '/');
                    if (slash == nullptr) return kNoMatch;
                    text = reinterpret_cast<const uchar*>(slash);
                    break;  // the slash is consumed by the loop increment
                }
                for (;;) {
                    if (t_ch == '\0') break;
                    // Skip ahead to the next occurrence of a literal that
                    // follows the star; nothing before it can start a match.
                    if (!isGlobSpecial(*p)) {
                        const uchar literal = fold ? toLower(*p) : *p;
                        while ((t_ch = *text) != '\0' && (match_slash || t_ch != '/')) {
                            if (fold) t_ch = toLower(t_ch);
                            if (t_ch == literal) break;
                            ++text;
                        }
                        // Ran off the end without finding the literal: no
                        // enclosing star can help either, because each of
                        // them only moves its start to the right, so what
                        // is left is a suffix of the text just scanned.
                        // Reporting a plain mismatch made every enclosing
                        // star retry - exponential in the number of stars
                        // (18 million calls for a 45-byte pattern found by
                        // the fuzzer, 33 with this abort).
                        if (t_ch != literal) return t_ch == '\0' ? kAbortAll : kNoMatch;
                    }
                    const int matched = doWild(p, text, fold);
                    if (matched != kNoMatch) {
                        if (!match_slash || matched != kAbortToStarStar) return matched;
                    } else if (!match_slash && t_ch == '/') {
                        return kAbortToStarStar;
                    }
                    t_ch = *++text;
                    if (fold) t_ch = toLower(t_ch);
                }
                return kAbortAll;
            }

            case '[': {
                p_ch = *++p;
                if (p_ch == '^') p_ch = '!';
                const bool negated = p_ch == '!';
                if (negated) p_ch = *++p;
                uchar prev_ch = 0;
                bool matched = false;
                do {
                    if (p_ch == '\0') return kAbortAll;
                    if (p_ch == '\\') {
                        p_ch = *++p;
                        if (p_ch == '\0') return kAbortAll;
                        if (t_ch == (fold ? toLower(p_ch) : p_ch)) matched = true;
                    } else if (p_ch == '-' && prev_ch != 0 && p[1] != '\0' && p[1] != ']') {
                        p_ch = *++p;
                        if (p_ch == '\\') {
                            p_ch = *++p;
                            if (p_ch == '\0') return kAbortAll;
                        }
                        if (t_ch <= p_ch && t_ch >= prev_ch) {
                            matched = true;
                        } else if (fold && isLower(t_ch)) {
                            const uchar upper = toUpper(t_ch);
                            if (upper <= p_ch && upper >= prev_ch) matched = true;
                        }
                        p_ch = 0;  // a range cannot start a new range
                    } else if (p_ch == '[' && p[1] == ':') {
                        const uchar* name_start = p + 2;
                        const uchar* scan = name_start;
                        while (*scan != '\0' && *scan != ']')
                            ++scan;
                        if (*scan == '\0') return kAbortAll;
                        const std::size_t length = static_cast<std::size_t>(scan - name_start);
                        if (length == 0 || scan[-1] != ':') {
                            // Not a [:name:] after all: a literal '['.
                            if (t_ch == '[') matched = true;
                        } else {
                            const char* name = reinterpret_cast<const char*>(name_start);
                            const uchar original = *text;
                            if (inNamedClass(name, length - 1, original) ||
                                (fold && inNamedClass(name, length - 1, toUpper(original))))
                                matched = true;
                            p = scan;
                            p_ch = 0;
                        }
                    } else if (t_ch == (fold ? toLower(p_ch) : p_ch)) {
                        matched = true;
                    }
                    prev_ch = p_ch;
                    p_ch = *++p;
                } while (p_ch != ']');
                if (matched == negated || t_ch == '/') return kNoMatch;
                continue;
            }
        }
    }
    return *text != '\0' ? kNoMatch : kMatch;
}

// Strips the unescaped trailing spaces gitignore ignores; "\ " keeps one.
std::string_view trimTrailingSpaces(std::string_view line) {
    std::size_t end = line.size();
    while (end > 0 && line[end - 1] == ' ') {
        // Count the backslashes before this space: an odd number escapes it.
        std::size_t backslashes = 0;
        while (backslashes < end - 1 && line[end - 2 - backslashes] == '\\')
            ++backslashes;
        if (backslashes % 2 == 1) break;
        --end;
    }
    return line.substr(0, end);
}

}  // namespace

bool wildmatch(std::string_view pattern, std::string_view text, bool case_insensitive) {
    const std::string p(pattern);
    const std::string t(text);
    return doWild(reinterpret_cast<const uchar*>(p.c_str()),
                  reinterpret_cast<const uchar*>(t.c_str()), case_insensitive) == kMatch;
}

IgnoreRules IgnoreRules::parse(std::string_view text, bool case_insensitive) {
    IgnoreRules parsed;
    parsed.case_insensitive_ = case_insensitive;

    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(begin, end - begin);
        begin = end + 1;

        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        line = trimTrailingSpaces(line);
        if (line.empty() || line.front() == '#') continue;

        Rule rule;
        if (line.front() == '!') {
            rule.negated = true;
            line.remove_prefix(1);
        } else if (line.size() >= 2 && line[0] == '\\' && (line[1] == '!' || line[1] == '#')) {
            line.remove_prefix(1);  // "\!" and "\#" are literal
        }
        if (!line.empty() && line.back() == '/') {
            rule.directory_only = true;
            line.remove_suffix(1);
        }
        if (line.empty()) continue;

        // A slash at the start or in the middle anchors the rule to the
        // ignore file's directory; a leading slash is then dropped.
        if (line.find('/') != std::string_view::npos) {
            rule.anchored = true;
            if (line.front() == '/') line.remove_prefix(1);
            if (line.empty()) continue;
        }
        rule.pattern.assign(line.data(), line.size());
        parsed.rules_.push_back(std::move(rule));
    }
    return parsed;
}

IgnoreRules::Verdict IgnoreRules::match(std::string_view relative_path, std::string_view name,
                                        bool is_directory) const {
    // Last matching rule wins, so walk backwards and stop at the first hit.
    for (auto it = rules_.rbegin(); it != rules_.rend(); ++it) {
        const Rule& rule = *it;
        if (rule.directory_only && !is_directory) continue;
        const bool hit = rule.anchored ? wildmatch(rule.pattern, relative_path, case_insensitive_)
                                       : wildmatch(rule.pattern, name, case_insensitive_);
        if (hit) return rule.negated ? Verdict::Include : Verdict::Ignore;
    }
    return Verdict::None;
}

bool isIgnored(const IgnoreLevel* level, std::string_view full_path, std::string_view name,
               bool is_directory) {
    std::string relative;
    for (; level != nullptr; level = level->parent.get()) {
        if (full_path.size() <= level->base.size() ||
            full_path.compare(0, level->base.size(), level->base) != 0)
            continue;
        relative.assign(level->virtual_prefix);
        relative.append(full_path.data() + level->base.size(),
                        full_path.size() - level->base.size());
        for (char& c : relative) {
            if (c == '\\') c = '/';
        }
        switch (level->rules.match(relative, name, is_directory)) {
            case IgnoreRules::Verdict::Ignore:
                return true;
            case IgnoreRules::Verdict::Include:
                return false;
            case IgnoreRules::Verdict::None:
                break;
        }
    }
    return false;
}

}  // namespace hyperfinder
