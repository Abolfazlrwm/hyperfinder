#include "doctest/doctest.h"

#include <hyperfinder/file_searcher.h>
#include "reference.hpp"
#include "temp_tree.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using hf_test::describeDifference;
using hf_test::padded;
using hf_test::TempTree;
using hyperfinder::FileSearcher;
using hyperfinder::Options;
using hyperfinder::SearchStats;
using hyperfinder::SortMode;

namespace fs = std::filesystem;

namespace {

// A tree of 64 directories x 40 matching files, the same shape used to
// reproduce the original race.
void buildReferenceTree(TempTree& tree) {
    for (int dir = 0; dir < 64; ++dir) {
        for (int file = 0; file < 40; ++file) {
            tree.makeFile("dir" + padded(dir, 2) + "/target_" + padded(file, 2) + ".txt");
        }
    }
}

// std::filesystem::remove_all follows a Windows junction with libstdc++ and
// recurses until the path limit, so a test that creates one must unlink it
// before the fixture directory is removed. Declare this after the TempTree so
// it is destroyed first.
struct LinkCleanup {
    fs::path link;

    ~LinkCleanup() {
        std::error_code ec;
        fs::remove(link, ec);
    }
};

}  // namespace

TEST_CASE("FileSearcher: results match a single-threaded reference walk") {
    TempTree tree("reference");
    buildReferenceTree(tree);
    tree.makeFile("unrelated.txt");
    tree.makeFile("dir00/other.log");

    FileSearcher searcher("target", tree.root());
    searcher.search();

    const std::vector<std::string> expected = hf_test::referenceMatches(tree.root(), "target");
    REQUIRE(expected.size() == 2560);

    const std::string difference = describeDifference(searcher.results(), expected);
    CHECK_MESSAGE(difference.empty(), difference);
}

TEST_CASE("FileSearcher: statistics separate files from directories") {
    TempTree tree("stats");
    for (int dir = 0; dir < 10; ++dir) {
        for (int file = 0; file < 5; ++file) {
            tree.makeFile("d" + padded(dir, 2) + "/f" + padded(file, 2) + ".txt");
        }
    }

    FileSearcher searcher("f", tree.root());
    searcher.search();

    const SearchStats stats = searcher.stats();
    CHECK(stats.files_scanned == 50);
    CHECK(stats.directories_scanned == 11);  // ten subdirectories plus the root
    CHECK(stats.paths_skipped == 0);
    CHECK(tree.countFiles() == 50);
}

TEST_CASE("FileSearcher: matching is case-insensitive") {
    TempTree tree("case");
    tree.makeFile("Alpha.TXT");
    tree.makeFile("beta.txt");
    tree.makeFile("GAMMA.log");

    const auto matchesFor = [&tree](const std::string& needle) {
        FileSearcher searcher(needle, tree.root());
        searcher.search();
        return searcher.results();
    };

    CHECK(matchesFor("alpha").size() == 1);
    CHECK(matchesFor("ALPHA").size() == 1);
    CHECK(matchesFor("AlPhA").size() == 1);
    CHECK(matchesFor("txt").size() == 2);
    CHECK(matchesFor("gamma").size() == 1);
    CHECK(matchesFor("nothing-here").empty());
}

TEST_CASE("FileSearcher: an empty directory yields no results") {
    TempTree tree("empty");

    FileSearcher searcher("anything", tree.root());
    searcher.search();

    CHECK(searcher.results().empty());
    CHECK(searcher.stats().files_scanned == 0);
    CHECK(searcher.stats().directories_scanned == 1);
}

TEST_CASE("FileSearcher: --max-results stops the scan at the limit") {
    TempTree tree("max_results");
    buildReferenceTree(tree);  // 64 x 40 = 2560 matches

    Options options;
    options.query = "target";
    options.root = tree.root().u8string();
    options.max_results = 5;
    FileSearcher searcher(options);
    searcher.search();

    // The walk stops cooperatively and the merge truncates in-flight
    // overshoot, so the count is exact even though discovery order varies.
    REQUIRE(searcher.results().size() == 5);
    for (const std::string& path : searcher.results())
        CHECK(path.find("target") != std::string::npos);
}

TEST_CASE("FileSearcher: --max-results ends the content scan early too") {
    TempTree tree("max_results_content");
    for (int i = 0; i < 12; ++i)
        tree.makeFile("log" + padded(i, 2) + ".txt", "needle inside\nplain line\n");

    Options options;
    options.content = "needle";
    options.root = tree.root().u8string();
    options.max_results = 3;
    FileSearcher searcher(options);
    searcher.search();

    // In content mode the limit counts matching files. Files already being
    // read when the flag goes up may still land, but the merge trims them,
    // so the count is exact - it used to overshoot by whatever was in flight.
    CHECK(searcher.results().size() == 3);
    // Every kept file contributed its one matching line, and no line of a
    // dropped file survived.
    CHECK(searcher.contentMatches().size() == 3);
    for (const hyperfinder::ContentMatch& match : searcher.contentMatches()) {
        CHECK(std::find(searcher.results().begin(), searcher.results().end(), match.path) !=
              searcher.results().end());
    }
}

TEST_CASE("FileSearcher: content-mode --max-results is exact under contention") {
    // Regression: with many workers, files that were already being read when
    // the limit was reached all landed, so --max-results 1 printed 2-4 files.
    TempTree tree("max_results_content_parallel");
    for (int dir = 0; dir < 24; ++dir) {
        for (int file = 0; file < 20; ++file)
            tree.makeFile("d" + padded(dir, 2) + "/f" + padded(file, 2) + ".txt",
                          "needle one\nother\nneedle two\n");
    }

    for (int run = 0; run < 10; ++run) {
        Options options;
        options.content = "needle";
        options.root = tree.root().u8string();
        options.max_results = 1;
        options.threads = 8;
        FileSearcher searcher(options);
        searcher.search();

        REQUIRE(searcher.results().size() == 1);
        // Both lines of the one kept file, nothing from any other file.
        REQUIRE(searcher.contentMatches().size() == 2);
        CHECK(searcher.contentMatches()[0].path == searcher.results()[0]);
        CHECK(searcher.contentMatches()[1].path == searcher.results()[0]);
    }
}

TEST_CASE("FileSearcher: an early stop is not reported as an unreadable path") {
    // Regression (Windows): after a --max-results stop, the enumerator read
    // GetLastError although FindNextFileW had not failed, and the stale value
    // surfaced as "N path(s) could not be read".
    TempTree tree("max_results_no_skips");
    buildReferenceTree(tree);

    for (int run = 0; run < 10; ++run) {
        Options options;
        options.query = "target";
        options.root = tree.root().u8string();
        options.max_results = 1;
        options.threads = 8;
        FileSearcher searcher(options);
        searcher.search();

        REQUIRE(searcher.results().size() == 1);
        CHECK(searcher.stats().paths_skipped == 0);
    }
}

TEST_CASE("FileSearcher: a second search() is not cut short by the first one's limit") {
    // Regression: the stop flag raised by --max-results was never reset, so
    // every later search() on the same object found nothing.
    TempTree tree("max_results_reuse");
    buildReferenceTree(tree);

    Options options;
    options.query = "target";
    options.root = tree.root().u8string();
    options.max_results = 4;
    FileSearcher searcher(options);

    searcher.search();
    REQUIRE(searcher.results().size() == 4);
    searcher.search();
    CHECK(searcher.results().size() == 4);
    CHECK(searcher.stats().directories_scanned > 0);
}

TEST_CASE("FileSearcher: --absolute reports absolute paths") {
    TempTree tree("absolute");
    tree.makeFile("here/target.txt");

    Options options;
    options.query = "target";
    options.root = tree.root().u8string();
    options.absolute_path = true;
    FileSearcher searcher(options);
    searcher.search();

    REQUIRE(searcher.results().size() == 1);
    CHECK(fs::path(searcher.results()[0]).is_absolute());
}

TEST_CASE("FileSearcher: --type d reports matching directories and still descends") {
    TempTree tree("type_dirs");
    tree.makeDir("target_dir");
    tree.makeFile("target_dir/inner_target.txt");
    tree.makeFile("plain.txt");

    Options options;
    options.query = "target";
    options.root = tree.root().u8string();

    // The historic default: files only, so the directory never appears.
    FileSearcher plain(options);
    plain.search();
    REQUIRE(plain.results().size() == 1);
    CHECK(plain.results()[0].find("inner_target.txt") != std::string::npos);

    // Directories only: the directory is reported under its own name, and the
    // file inside it is not.
    options.types = "d";
    FileSearcher dirs(options);
    dirs.search();
    REQUIRE(dirs.results().size() == 1);
    CHECK(dirs.results()[0].find("target_dir") != std::string::npos);

    // Both kinds: the directory and the file inside it both come out - the
    // descent is independent of whether the directory itself matched.
    options.types = "df";
    FileSearcher both(options);
    both.search();
    CHECK(both.results().size() == 2);
}

TEST_CASE("FileSearcher: --type l reports links without following them") {
#if defined(_WIN32)
    CHECK(true);  // link creation needs privileges on Windows; junctions cover
                  // the same code path in the cycle tests
#else
    TempTree tree("type_links");
    tree.makeFile("real.txt");
    std::error_code link_ec;
    fs::create_symlink(tree.root() / "real.txt", tree.root() / "alias.txt", link_ec);
    REQUIRE_FALSE(link_ec);

    Options options;
    options.query = "alias";
    options.root = tree.root().u8string();
    options.types = "l";
    FileSearcher links(options);
    links.search();

    // The link is reported by its own name, and the target file was never
    // read: without --follow-symlinks the scan does not look through it.
    REQUIRE(links.results().size() == 1);
    CHECK(links.results()[0].find("alias.txt") != std::string::npos);
#endif
}

TEST_CASE("FileSearcher: a root that is not a directory is an error") {
    TempTree tree("badroot");
    const fs::path file = tree.makeFile("plain.txt");

    FileSearcher missing("x", tree.root() / "does-not-exist");
    CHECK_THROWS_AS(missing.search(), std::runtime_error);

    FileSearcher notADir("x", file);
    CHECK_THROWS_AS(notADir.search(), std::runtime_error);
}

TEST_CASE("FileSearcher: reaches a file far down a deep tree") {
    TempTree tree("deep");

    // Windows cannot open paths longer than MAX_PATH (260) without a \\?\ prefix,
    // so the depth is chosen to keep the whole path comfortably below that.
    // Under %TEMP% this yields roughly 80-90 levels; see the README limitations.
    constexpr std::size_t kPathBudget = 240;
    const std::size_t base_length = tree.root().string().size();
    REQUIRE(base_length < kPathBudget);
    const int levels =
        static_cast<int>(std::min<std::size_t>(100, (kPathBudget - base_length) / 2));
    REQUIRE(levels >= 20);

    std::string relative;
    for (int level = 0; level < levels; ++level) {
        relative += "d/";
    }
    tree.makeFile(relative + "needle.txt");

    FileSearcher searcher("needle", tree.root());
    searcher.search();

    CHECK(searcher.results().size() == 1);
    CHECK(searcher.stats().directories_scanned == static_cast<std::uint64_t>(levels) + 1);
    CHECK(searcher.stats().paths_skipped == 0);
}

TEST_CASE("FileSearcher: handles 3000 files in a single directory") {
    TempTree tree("wide");
    for (int file = 0; file < 3000; ++file) {
        tree.makeFile("w_" + padded(file, 4) + ".txt");
    }

    FileSearcher searcher("w_", tree.root());
    searcher.search();

    CHECK(searcher.results().size() == 3000);
    CHECK(searcher.stats().files_scanned == 3000);
    CHECK(searcher.stats().directories_scanned == 1);
}

TEST_CASE("FileSearcher: a symlink cycle does not cause an endless scan") {
    TempTree tree("symlink");
    tree.makeFile("a/b/file.txt");

    const fs::path link = tree.root() / "a" / "loop";
    std::error_code ec;
    fs::create_directory_symlink(tree.root(), link, ec);
    if (ec || !fs::exists(link)) {
        // Printed directly: doctest hides MESSAGE/WARN_MESSAGE unless the run is
        // verbose, and a skipped test should be visible in a plain ctest run.
        std::cout << "[ skip ] symlink cycle test: cannot create directory symlinks here ("
                  << ec.message() << ")\n";
        return;
    }

    FileSearcher searcher("file", tree.root());
    searcher.search();

    // One real file, not one per traversal level.
    CHECK(searcher.results().size() == 1);
}

#if defined(_WIN32)
TEST_CASE("FileSearcher: a Windows junction cycle does not cause an endless scan") {
    TempTree tree("junction");
    tree.makeFile("a/b/file.txt");

    const fs::path link = tree.root() / "a" / "loop";
    // Junctions can be created without administrator rights, unlike symlinks,
    // and there is no portable API for them. libstdc++ also reports a junction
    // as a plain directory, which is exactly the case the searcher has to catch.
    const std::string command =
        "cmd /c mklink /J \"" + link.string() + "\" \"" + tree.root().string() + "\" >nul 2>&1";
    const int result = std::system(command.c_str());
    if (result != 0 || !fs::exists(link)) {
        std::cout << "[ skip ] junction cycle test: cannot create a junction here (exit code "
                  << result << ")\n";
        return;
    }
    LinkCleanup cleanup{link};

    FileSearcher searcher("file", tree.root());
    searcher.search();

    CHECK(searcher.results().size() == 1);
}
#endif

TEST_CASE("FileSearcher: --sort orders by size and mtime with path tie-breaks") {
    TempTree tree("sort_order");
    tree.makeFile("beta.txt", std::string(10, 'b'));
    tree.makeFile("alpha.txt", std::string(10, 'a'));
    tree.makeFile("huge.txt", std::string(100, 'h'));
    tree.makeFile("tiny.txt", "x");

    Options options;
    options.query = "txt";
    options.root = tree.root().u8string();
    options.sort_mode = SortMode::Size;
    FileSearcher searcher(options);
    searcher.search();

    // Largest first; equal sizes fall back to the path order, so alpha and
    // beta keep a deterministic order whatever the workers did.
    const std::vector<std::string>& results = searcher.results();
    REQUIRE(results.size() == 4);
    CHECK(results[0].find("huge.txt") != std::string::npos);
    CHECK(results[1].find("alpha.txt") != std::string::npos);
    CHECK(results[2].find("beta.txt") != std::string::npos);
    CHECK(results[3].find("tiny.txt") != std::string::npos);

    // mtime: newest first. The timestamps are set explicitly so the test does
    // not depend on when the filesystem happened to create the files.
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    fs::last_write_time(tree.root() / "tiny.txt", now, ec);
    fs::last_write_time(tree.root() / "alpha.txt", now - std::chrono::hours(30), ec);
    fs::last_write_time(tree.root() / "huge.txt", now - std::chrono::hours(48), ec);
    fs::last_write_time(tree.root() / "beta.txt", now - std::chrono::hours(24 * 9), ec);
    REQUIRE_FALSE(ec);

    Options time_options;
    time_options.query = "txt";
    time_options.root = tree.root().u8string();
    time_options.sort_mode = SortMode::Mtime;
    FileSearcher by_time(time_options);
    by_time.search();

    const std::vector<std::string>& newest_first = by_time.results();
    REQUIRE(newest_first.size() == 4);
    CHECK(newest_first[0].find("tiny.txt") != std::string::npos);
    CHECK(newest_first[1].find("alpha.txt") != std::string::npos);
    CHECK(newest_first[2].find("huge.txt") != std::string::npos);
    CHECK(newest_first[3].find("beta.txt") != std::string::npos);

    // Top-N applies AFTER the sort: with a size order the limit means "the
    // two biggest files", not "the first two the walk happened to find".
    Options top_two = options;
    top_two.max_results = 2;
    FileSearcher limited(top_two);
    limited.search();

    REQUIRE(limited.results().size() == 2);
    CHECK(limited.results()[0].find("huge.txt") != std::string::npos);
    CHECK(limited.results()[1].find("alpha.txt") != std::string::npos);
}

#if defined(_WIN32)
TEST_CASE("Windows: only name-surrogate reparse points count as links") {
    CHECK(hyperfinder::isLinkReparseTag(0xA000000Cu));  // IO_REPARSE_TAG_SYMLINK
    CHECK(hyperfinder::isLinkReparseTag(0xA0000003u));  // IO_REPARSE_TAG_MOUNT_POINT (junction)
    CHECK(hyperfinder::isLinkReparseTag(0xA000001Du));  // IO_REPARSE_TAG_LX_SYMLINK
    CHECK_FALSE(hyperfinder::isLinkReparseTag(0x8000001Bu));  // IO_REPARSE_TAG_APPEXECLINK
    CHECK_FALSE(hyperfinder::isLinkReparseTag(0x80000013u));  // IO_REPARSE_TAG_DEDUP
    CHECK_FALSE(hyperfinder::isLinkReparseTag(0x80000017u));  // IO_REPARSE_TAG_WOF
    CHECK_FALSE(hyperfinder::isLinkReparseTag(0x9000001Au));  // IO_REPARSE_TAG_CLOUD
}

TEST_CASE("Windows: app execution aliases are reported as files") {
    // Regression: every reparse point used to be treated as a link, so
    // "hyperfinder python.exe %LOCALAPPDATA%\Microsoft\WindowsApps" found
    // nothing. The aliases only exist on machines with Store apps, so the
    // case checks whatever this machine has and skips when there is none.
    wchar_t local[MAX_PATH];
    const DWORD length = ::GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return;
    const fs::path aliases = fs::path(std::wstring(local, length)) / "Microsoft" / "WindowsApps";

    std::size_t expected = 0;
    WIN32_FIND_DATAW data;
    const HANDLE handle = ::FindFirstFileExW((aliases / "*.exe").c_str(), FindExInfoBasic, &data,
                                             FindExSearchNameMatch, nullptr, 0);
    if (handle != INVALID_HANDLE_VALUE) {
        do {
            const DWORD attributes = data.dwFileAttributes;
            if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
                (attributes & FILE_ATTRIBUTE_HIDDEN) == 0 &&
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                !hyperfinder::isLinkReparseTag(data.dwReserved0))
                ++expected;
        } while (::FindNextFileW(handle, &data));
        ::FindClose(handle);
    }
    if (expected == 0) {
        MESSAGE("no app execution aliases on this machine; nothing to check");
        return;
    }

    Options options;
    options.query = ".exe";
    options.root = aliases.u8string();
    options.max_depth = 0;
    FileSearcher searcher(options);
    searcher.search();
    CHECK(searcher.results().size() >= expected);
}
#endif
