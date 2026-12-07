#include "doctest/doctest.h"

#include <hyperfinder/file_searcher.h>
#include <hyperfinder/ignore.h>
#include "temp_tree.hpp"

#include <algorithm>
#include <chrono>
#include <random>
#include <string>
#include <vector>

using hf_test::TempTree;
using hyperfinder::FileSearcher;
using hyperfinder::IgnoreRules;
using hyperfinder::Options;
using hyperfinder::wildmatch;
using Verdict = hyperfinder::IgnoreRules::Verdict;

namespace fs = std::filesystem;

namespace {

struct Case {
    const char* pattern;
    const char* text;
    bool expected;
};

// Paths below the search root, with '/' separators, so the expectations read
// the same on every platform.
std::vector<std::string> relativeResults(const Options& options, const fs::path& root) {
    FileSearcher searcher(options);
    searcher.search();
    std::vector<std::string> out;
    for (const std::string& path : searcher.results())
        out.push_back(fs::u8path(path).lexically_relative(root).generic_u8string());
    std::sort(out.begin(), out.end());
    return out;
}

Options everythingUnder(const fs::path& root) {
    Options options;
    options.root = root.u8string();
    options.respect_gitignore = true;
    return options;
}

}  // namespace

TEST_CASE("wildmatch: literals, ? and * stay inside one path component") {
    const Case cases[] = {
        {"foo", "foo", true},
        {"bar", "foo", false},
        {"", "", true},
        {"???", "foo", true},
        {"??", "foo", false},
        {"*", "foo", true},
        {"f*", "foo", true},
        {"*f", "foo", false},
        {"*foo*", "foo", true},
        {"*ob*a*r*", "foobar", true},
        {"*ab", "aaaaaaabababab", true},
        {"foo\\*", "foo*", true},
        {"foo\\*bar", "foobar", false},
        {"foo/*", "foo/bar", true},
        {"foo/*", "foo/bba/arr", false},
        {"foo*", "foo/bba/arr", false},
        {"foo**", "foo/bba/arr", false},
        {"foo/*arr", "foo/bba/arr", false},
        {"foo?bar", "foo/bar", false},
        {"foo[/]bar", "foo/bar", false},
        {"*.c", "mozilla-sha1/sha1.c", false},
    };
    for (const Case& c : cases) {
        INFO("pattern=" << c.pattern << " text=" << c.text);
        CHECK(wildmatch(c.pattern, c.text) == c.expected);
    }
}

TEST_CASE("wildmatch: ** spans whole directories only at component boundaries") {
    const Case cases[] = {
        {"foo/**", "foo/bba/arr", true},
        {"foo/**arr", "foo/bba/arr", false},
        {"foo/**z", "foo/bba/arr", false},
        {"**/foo", "foo", true},
        {"**/foo", "XXX/foo", true},
        {"**/foo", "bar/baz/foo", true},
        {"*/foo", "bar/baz/foo", false},
        {"**/bar*", "foo/bar/baz", false},
        {"**/bar/*", "deep/foo/bar/baz", true},
        {"**/bar/*", "deep/foo/bar/baz/", false},
        {"**/bar/**", "deep/foo/bar/baz/", true},
        {"**/bar/*", "deep/foo/bar", false},
        {"**/bar/**", "deep/foo/bar/", true},
        {"**/bar**", "foo/bar/baz", false},
        {"*/bar/**", "foo/bar/baz/x", true},
        {"*/bar/**", "deep/foo/bar/baz/x", false},
        {"**/bar/*/*", "deep/foo/bar/baz/x", true},
        {"**/*.c", "mozilla-sha1/sha1.c", true},
        {"a/**/b", "a/b", true},
        {"a/**/b", "a/x/y/b", true},
    };
    for (const Case& c : cases) {
        INFO("pattern=" << c.pattern << " text=" << c.text);
        CHECK(wildmatch(c.pattern, c.text) == c.expected);
    }
}

TEST_CASE("wildmatch: bracket expressions") {
    const Case cases[] = {
        {"\\[ab]", "[ab]", true},
        {"[[]ab]", "[ab]", true},
        {"[[:]ab]", "[ab]", true},
        {"[[::]ab]", "[ab]", false},
        {"[[:digit]ab]", "[ab]", true},
        {"a[c-c]st", "acrt", false},
        {"a[c-c]rt", "acrt", true},
        {"[!a-c]", "d", true},
        {"[!a-c]", "b", false},
        {"[^a-c]", "d", true},
        {"[]]", "]", true},
        {"[[:alpha:]][[:digit:]][[:upper:]]", "a1B", true},
        {"[[:digit:][:upper:][:space:]]", "a", false},
        {"[[:digit:][:upper:][:space:]]", "A", true},
        {"[[:xdigit:]]", "f", true},
        {"[a-z]", "/", false},
        {"[unterminated", "u", false},
    };
    for (const Case& c : cases) {
        INFO("pattern=" << c.pattern << " text=" << c.text);
        CHECK(wildmatch(c.pattern, c.text) == c.expected);
    }
}

TEST_CASE("wildmatch: pathological patterns finish quickly") {
    const auto start = std::chrono::steady_clock::now();
    CHECK(wildmatch("-*-*-*-*-*-*-12-*-*-*-m-*-*-*",
                    "-adobe-courier-bold-o-normal--12-120-75-75-m-70-iso8859-1"));
    CHECK_FALSE(wildmatch("-*-*-*-*-*-*-12-*-*-*-m-*-*-*",
                          "-adobe-courier-bold-o-normal--12-120-75-75-X-70-iso8859-1"));
    CHECK(wildmatch("XXX/*/*/*/*/*/*/12/*/*/*/m/*/*/*",
                    "XXX/adobe/courier/bold/o/normal//12/120/75/75/m/70/iso8859/1"));
    CHECK_FALSE(wildmatch("a*a*a*a*a*a*a*a*a*a*a*a*b", std::string(200, 'a')));
    CHECK_FALSE(wildmatch("**/a*a*a*a*a*a*a*a*a*a*b", "x/y/" + std::string(200, 'a')));
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed < std::chrono::seconds(2));
}

TEST_CASE("wildmatch: many stars and a late mismatch stay cheap") {
    // Regression: found by the ignore fuzzer
    // (fuzz/corpus/ignore/timeout-a81b1810...). A star whose literal never
    // appears again reported a plain mismatch, so every enclosing star
    // retried from its next position: 18 million recursive calls for this
    // 45-byte pattern, more than 10 seconds under the sanitizers. A crafted
    // .gitignore could stall a --gitignore scan that way.
    const std::string pattern = "a*a*aa*a*aa*a*a*aa*a*aa*a*aa*a*a*a**a*a*a*a\\a";
    const std::string path = "aaaaaaa\x81"
                             "aal\xf8"
                             "aaa*aa*a**aa*aa*a**a*a*a\x81"
                             "a\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f"
                             "aa*aa*a**a*a*a\x81"
                             "a\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f"
                             "\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f"
                             "\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f"
                             "aaaaac\x7f\x7f\x7f\x7f\x7f\x7f\x7f";
    const std::string long_path = std::string(4000, 'a') + "c";
    const auto start = std::chrono::steady_clock::now();
    CHECK_FALSE(wildmatch(pattern, path));
    CHECK_FALSE(wildmatch(pattern, path, true));
    CHECK_FALSE(wildmatch("*a*a*a*a*a*a*a*a*a*a*a*a*b", long_path));
    CHECK(wildmatch("*a*a*a*a*a*a*a*a*a*a*a*a*c", long_path));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}

TEST_CASE("wildmatch: the linear matcher agrees with git's backtracking algorithm") {
    // WildPattern replaced a port of git's recursive dowild(). The old
    // algorithm is kept as a reference; on small random inputs built from
    // every kind of token, the two must give the same answer every time.
    const char* const fragments[] = {
        "a",   "b",  "A", "/", "*", "**",  "?",    "[ab]", "[!a]", "[a-c]", "[^/]", "[[:alpha:]]",
        "\\*", "\\", "[", "]", "-", "**/", "/**/", "/**",  "[]a]", "[A-Z]", "\\/",  "[[:upper:]]"};
    const char text_bytes[] = {'a', 'b', 'A', 'B', '/', '*', '[', ']', '-', '\\'};
    std::mt19937 random(20261207u);
    std::uniform_int_distribution<std::size_t> fragment_count(0, 6);
    std::uniform_int_distribution<std::size_t> fragment_pick(0, std::size(fragments) - 1);
    std::uniform_int_distribution<std::size_t> text_length(0, 10);
    std::uniform_int_distribution<std::size_t> byte_pick(0, std::size(text_bytes) - 1);

    std::size_t disagreements = 0;
    for (int round = 0; round < 150000; ++round) {
        std::string pattern;
        for (std::size_t k = fragment_count(random); k > 0; --k)
            pattern += fragments[fragment_pick(random)];
        std::string text;
        for (std::size_t k = text_length(random); k > 0; --k)
            text.push_back(text_bytes[byte_pick(random)]);
        for (const bool fold : {false, true}) {
            const bool fast = wildmatch(pattern, text, fold);
            const bool reference = hyperfinder::detail::wildmatchBacktracking(pattern, text, fold);
            if (fast != reference && ++disagreements <= 5) {
                INFO("pattern=" << pattern << " text=" << text << " fold=" << fold);
                CHECK(fast == reference);
            }
        }
    }
    CHECK(disagreements == 0);
}

TEST_CASE("wildmatch: hostile patterns cost time proportional to their size") {
    // Second fuzzer finding (fuzz/corpus/ignore/timeout-94c1b95f...): with a
    // '/' in the path, the backtracking matcher stayed exponential even after
    // the first fix. The linear matcher has no such inputs.
    const std::string stars = "a*a*aa*a*a*a**a*a*a*a\\a*a**a*a*a*a\\a";
    const std::string path =
        "aaaaaaa\x81"
        "aal\xf8"
        "aaa*aa*a**aa*a*aa*a*a*aa*a*aa*a*aa*a*a*a**a*a*a*a\\a\xff\xffq\xfc*\xa1/<";
    std::string many_stars;
    for (int i = 0; i < 200; ++i)
        many_stars += "*a";
    const std::string long_path = std::string(3000, 'a') + "/" + std::string(3000, 'a');
    const auto start = std::chrono::steady_clock::now();
    CHECK_FALSE(wildmatch(stars, path));
    CHECK_FALSE(wildmatch(many_stars + "b", long_path));
    CHECK_FALSE(wildmatch("**/" + many_stars + "b", long_path, true));
    CHECK(wildmatch("**/" + many_stars, long_path));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
}

TEST_CASE("wildmatch: case folding is ASCII-only and opt-in") {
    CHECK_FALSE(wildmatch("FOO", "foo"));
    CHECK(wildmatch("FOO", "foo", true));
    CHECK(wildmatch("*.LOG", "debug.log", true));
    CHECK(wildmatch("[A-Z]", "q", true));
    CHECK(wildmatch("[[:upper:]]", "q", true));
    // Bytes above 0x7F are compared as they are.
    CHECK_FALSE(wildmatch("\xc3\x89", "\xc3\xa9", true));
}

TEST_CASE("IgnoreRules: gitignore syntax") {
    const IgnoreRules rules = IgnoreRules::parse("# a comment\n"
                                                 "\n"
                                                 "*.log\n"
                                                 "!keep.log\n"
                                                 "build/\n"
                                                 "/top.txt\n"
                                                 "docs/**/*.tmp\n"
                                                 "\\#hash\n"
                                                 "\\!bang\n"
                                                 "trail   \n"
                                                 "esc\\ \n",
                                                 false);
    CHECK(rules.size() == 9);

    CHECK(rules.match("a.log", "a.log", false) == Verdict::Ignore);
    CHECK(rules.match("sub/x.log", "x.log", false) == Verdict::Ignore);
    CHECK(rules.match("keep.log", "keep.log", false) == Verdict::Include);

    // "build/" only matches directories, at any depth.
    CHECK(rules.match("build", "build", true) == Verdict::Ignore);
    CHECK(rules.match("deep/build", "build", true) == Verdict::Ignore);
    CHECK(rules.match("build", "build", false) == Verdict::None);

    // A leading slash anchors to the ignore file's directory.
    CHECK(rules.match("top.txt", "top.txt", false) == Verdict::Ignore);
    CHECK(rules.match("sub/top.txt", "top.txt", false) == Verdict::None);

    CHECK(rules.match("docs/c.tmp", "c.tmp", false) == Verdict::Ignore);
    CHECK(rules.match("docs/a/b/c.tmp", "c.tmp", false) == Verdict::Ignore);
    CHECK(rules.match("other/docs/c.tmp", "c.tmp", false) == Verdict::None);

    CHECK(rules.match("#hash", "#hash", false) == Verdict::Ignore);
    CHECK(rules.match("!bang", "!bang", false) == Verdict::Ignore);
    CHECK(rules.match("trail", "trail", false) == Verdict::Ignore);
    CHECK(rules.match("esc ", "esc ", false) == Verdict::Ignore);
    CHECK(rules.match("esc", "esc", false) == Verdict::None);
    CHECK(rules.match("readme.md", "readme.md", false) == Verdict::None);
}

TEST_CASE("IgnoreRules: CRLF files and empty input") {
    const IgnoreRules crlf = IgnoreRules::parse("a.txt\r\nb.txt\r\n", false);
    CHECK(crlf.size() == 2);
    CHECK(crlf.match("a.txt", "a.txt", false) == Verdict::Ignore);
    CHECK(IgnoreRules::parse("", false).empty());
    CHECK(IgnoreRules::parse("# only\n\n   \n!\n/\n", false).empty());
}

TEST_CASE("--gitignore: rules, negation and a nested .gitignore") {
    TempTree tree("gitignore_nested");
    tree.makeFile(".gitignore", "*.log\nbuild/\n!important.log\n");
    tree.makeFile("a.txt");
    tree.makeFile("b.log");
    tree.makeFile("important.log");
    tree.makeFile("build/out.txt");
    tree.makeFile("src/c.txt");
    tree.makeFile("src/d.log");
    // A deeper file overrides: it re-includes d.log and drops every .txt.
    tree.makeFile("src/.gitignore", "!d.log\n*.txt\n");

    Options plain = everythingUnder(tree.root());
    plain.respect_gitignore = false;
    CHECK(relativeResults(plain, tree.root()) ==
          std::vector<std::string>{"a.txt", "b.log", "build/out.txt", "important.log", "src/c.txt",
                                   "src/d.log"});

    CHECK(relativeResults(everythingUnder(tree.root()), tree.root()) ==
          std::vector<std::string>{"a.txt", "important.log", "src/d.log"});
}

TEST_CASE("--gitignore: rules above the search root and .git/info/exclude apply") {
    TempTree tree("gitignore_ancestors");
    tree.makeDir(".git/info");
    tree.makeFile(".git/info/exclude", "secret*\n");
    tree.makeFile(".gitignore", "*.log\n/app/generated/\n");
    tree.makeFile("app/main.txt");
    tree.makeFile("app/debug.log");
    tree.makeFile("app/secret.txt");
    tree.makeFile("app/generated/x.txt");
    // Anchored to the repository root, so this one is NOT ignored.
    tree.makeFile("app/app/generated/y.txt");

    const fs::path app = tree.root() / "app";
    CHECK(relativeResults(everythingUnder(app), app) ==
          std::vector<std::string>{"app/generated/y.txt", "main.txt"});
}

TEST_CASE("--gitignore: the .git directory is never reported, even with --hidden") {
    TempTree tree("gitignore_dotgit");
    tree.makeFile(".git/HEAD", "ref: refs/heads/main\n");
    tree.makeFile(".git/objects/ab/cdef");
    tree.makeFile(".gitignore", "*.tmp\n");
    tree.makeFile(".env");
    tree.makeFile("x.tmp");

    Options options = everythingUnder(tree.root());
    options.include_hidden = true;
    CHECK(relativeResults(options, tree.root()) == std::vector<std::string>{".env", ".gitignore"});
}

TEST_CASE("--gitignore: an ignored directory is not descended into") {
    TempTree tree("gitignore_prune");
    tree.makeFile(".gitignore", "node_modules/\n");
    for (int i = 0; i < 20; ++i)
        tree.makeFile("node_modules/pkg" + std::to_string(i) + "/index.js");
    tree.makeFile("index.js");

    Options options = everythingUnder(tree.root());
    FileSearcher searcher(options);
    searcher.search();
    REQUIRE(searcher.results().size() == 1);
    // Pruned, not filtered: the 20 package directories were never listed.
    CHECK(searcher.stats().directories_scanned == 1);
}

#if defined(_WIN32) || defined(__APPLE__)
TEST_CASE("--gitignore: rules fold case where git does (Windows, macOS)") {
    TempTree tree("gitignore_case");
    tree.makeFile(".gitignore", "*.LOG\n");
    tree.makeFile("debug.log");
    tree.makeFile("keep.txt");
    CHECK(relativeResults(everythingUnder(tree.root()), tree.root()) ==
          std::vector<std::string>{"keep.txt"});
}
#endif
