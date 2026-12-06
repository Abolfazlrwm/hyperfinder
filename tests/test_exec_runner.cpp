#include "doctest/doctest.h"

#include <hyperfinder/exec_runner.h>
#include "temp_tree.hpp"

#include <filesystem>
#include <fstream>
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

namespace fs = std::filesystem;

// The helpers and the product code live in their own namespaces; the searcher
// tests use the same two usings.
using namespace hyperfinder;
using namespace hf_test;

TEST_CASE("runExecPerMatch spawns directly and reports failures") {
    TempTree tree("exec_runner");
    tree.makeFile("one.txt");
    const std::string one = (tree.root() / "one.txt").u8string();

    // A command that succeeds for every path.
#if defined(_WIN32)
    const auto ok = runExecPerMatch({"cmd.exe", "/c", "exit", "0"}, {one});
#else
    const auto ok = runExecPerMatch({"true"}, {one});
#endif
    CHECK(ok.ran == 1);
    CHECK(ok.failures.empty());

    // A command that fails: collected, not thrown, one line per failure.
#if defined(_WIN32)
    const auto failing = runExecPerMatch({"cmd.exe", "/c", "exit", "3"}, {one});
#else
    const auto failing = runExecPerMatch({"false"}, {one});
#endif
    CHECK(failing.ran == 1);
    REQUIRE(failing.failures.size() == 1);
    CHECK(failing.failures[0].find("exited with status") != std::string::npos);
#if !defined(_WIN32)
    CHECK(failing.failures[0].find("status 1") != std::string::npos);
#endif

    // A program that does not exist is a spawn failure with a reason, and
    // nothing was counted as run.
    const auto missing = runExecPerMatch({"hyperfinder-no-such-program-xyz"}, {one});
    CHECK(missing.ran == 0);
    REQUIRE(missing.failures.size() == 1);
    CHECK(missing.failures[0].find("could not spawn") != std::string::npos);

#if !defined(_WIN32)
    // {} is replaced wherever it appears - twice in one token is fine - and a
    // template without it gets the path appended, xargs style. touch and cp
    // prove the substitution on the filesystem itself; Windows covers the same
    // spawn machinery above without needing a file-creating command.
    const auto made = runExecPerMatch({"touch", "{}.seen"}, {one});
    CHECK(made.ran == 1);
    CHECK(made.failures.empty());
    CHECK(fs::exists(tree.root() / "one.txt.seen"));

    const auto copied = runExecPerMatch({"cp", "{}", "{}.copy"}, {one});
    CHECK(copied.failures.empty());
    CHECK(fs::exists(tree.root() / "one.txt.copy"));

    const auto appended = runExecPerMatch({"touch"}, {one + ".appended"});
    CHECK(appended.failures.empty());
    CHECK(fs::exists(fs::u8path(one + ".appended")));
#endif
}

TEST_CASE("runExecPerMatch keeps going after a failure and counts runs") {
    TempTree tree("exec_mixed");
    tree.makeFile("a.txt");
    tree.makeFile("b.txt");

#if defined(_WIN32)
    const auto mixed =
        runExecPerMatch({"cmd.exe", "/c", "exit", "1"},
                        {(tree.root() / "a.txt").u8string(), (tree.root() / "b.txt").u8string()});
#else
    const auto mixed = runExecPerMatch(
        {"false"}, {(tree.root() / "a.txt").u8string(), (tree.root() / "b.txt").u8string()});
#endif
    CHECK(mixed.ran == 2);
    CHECK(mixed.failures.size() == 2);
}

TEST_CASE("runExecBatch runs one command with every path") {
    TempTree tree("exec_batch");
    tree.makeFile("a.txt");
    tree.makeFile("b.txt");
    const std::string one = (tree.root() / "a.txt").u8string();
    const std::string two = (tree.root() / "b.txt").u8string();

#if !defined(_WIN32)
    // A token that is exactly {} fans out into one argument per path: one
    // touch invocation touches both files.
    const auto both = runExecBatch({"touch", "{}"}, {one, two});
    CHECK(both.ran == 1);
    CHECK(both.failures.empty());
    CHECK(fs::exists(fs::u8path(one)));
    CHECK(fs::exists(fs::u8path(two)));

    // A token that only contains {} gets the paths joined by single spaces,
    // textually: the shell receives ONE argument holding both paths, the way
    // "echo files: {}" would. touch is no good here - the joined absolute
    // paths contain slashes, so the textual form is for programs that parse
    // the string, not for filenames.
    const std::string script = "printf '%s\\n' \"$@\" > " + (tree.root() / "joined.txt").u8string();
    const auto joined =
        runExecBatch({"sh", "-c", script, "hyperfinder-sh", "files: {}"}, {one, two});
    CHECK(joined.ran == 1);
    CHECK(joined.failures.empty());
    std::ifstream seen(tree.root() / "joined.txt");
    std::string line;
    REQUIRE(std::getline(seen, line));
    CHECK(line == "files: " + one + " " + two);

    // A template without {} appends every path, xargs style.
    const auto appended = runExecBatch({"touch"}, {one + ".app", two + ".app"});
    CHECK(appended.failures.empty());
    CHECK(fs::exists(fs::u8path(one + ".app")));
    CHECK(fs::exists(fs::u8path(two + ".app")));
#endif

    // Nothing to act on: no command runs at all, and nothing fails.
    const auto idle = runExecBatch({"true"}, {});
    CHECK(idle.ran == 0);
    CHECK(idle.failures.empty());

    // One command, one failure - the batch form has no per-path reports.
#if defined(_WIN32)
    const auto failing = runExecBatch({"cmd.exe", "/c", "exit", "3"}, {one});
#else
    const auto failing = runExecBatch({"false"}, {one});
#endif
    CHECK(failing.ran == 1);
    REQUIRE(failing.failures.size() == 1);
    CHECK(failing.failures[0].find("exited with status") != std::string::npos);

    // A program that does not exist reports the spawn failure together with
    // how many paths were at stake.
    const auto missing = runExecBatch({"hyperfinder-no-such-program-xyz"}, {one, two});
    CHECK(missing.ran == 0);
    REQUIRE(missing.failures.size() == 1);
    CHECK(missing.failures[0].find("could not spawn") != std::string::npos);
    CHECK(missing.failures[0].find("2 path(s)") != std::string::npos);
}

TEST_CASE("an empty command template runs nothing") {
    // Without the guard the path itself would be spawned as the program.
    const auto per_match = runExecPerMatch({}, {"anything"});
    CHECK(per_match.ran == 0);
    CHECK(per_match.failures.empty());
    const auto batch = runExecBatch({}, {"anything"});
    CHECK(batch.ran == 0);
    CHECK(batch.failures.empty());
}

#if defined(_WIN32)

namespace {

// Restores the working directory when a test changes it. Declare it after the
// TempTree, so the directory is left before the tree is removed.
struct CurrentDirectoryGuard {
    fs::path saved = fs::current_path();

    ~CurrentDirectoryGuard() {
        std::error_code ec;
        fs::current_path(saved, ec);
    }
};

fs::path systemDirectory() {
    wchar_t buffer[MAX_PATH];
    const UINT length = ::GetSystemDirectoryW(buffer, MAX_PATH);
    REQUIRE(length > 0);
    return fs::path(std::wstring(buffer, length));
}

std::wstring lower(std::wstring text) {
    for (wchar_t& c : text) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return text;
}

}  // namespace

TEST_CASE("Windows: a bare program name never resolves to the current directory") {
    TempTree tree("exec_planting");
    tree.makeFile("x.txt");
    fs::copy_file(systemDirectory() / "cmd.exe", tree.root() / "hfplanted.exe");
    CurrentDirectoryGuard guard;
    fs::current_path(tree.root());

    // CreateProcessW's own search would find .\hfplanted.exe first; the
    // runner's PATH search must not.
    CHECK(detail::resolveWindowsProgram(L"hfplanted").empty());
    const auto bare = runExecPerMatch({"hfplanted", "/c", "exit", "0"}, {"x.txt"});
    CHECK(bare.ran == 0);
    REQUIRE(bare.failures.size() == 1);
    CHECK(bare.failures[0].find("not found on PATH") != std::string::npos);

    // An explicit relative path is a deliberate choice and still runs.
    const auto explicit_path = runExecPerMatch({".\\hfplanted.exe", "/c", "exit", "0"}, {"x.txt"});
    CHECK(explicit_path.ran == 1);
    CHECK(explicit_path.failures.empty());
}

TEST_CASE("Windows: PATH lookup applies PATHEXT the way a shell does") {
    const std::wstring cmd = lower(detail::resolveWindowsProgram(L"cmd"));
    REQUIRE_FALSE(cmd.empty());
    CHECK(cmd.size() > 8);
    CHECK(cmd.substr(cmd.size() - 8) == L"\\cmd.exe");
    CHECK(lower(detail::resolveWindowsProgram(L"cmd.exe")) == cmd);
    CHECK(detail::resolveWindowsProgram(L"hyperfinder-no-such-program-xyz").empty());
}

TEST_CASE("Windows: batch scripts are recognised and their arguments vetted") {
    CHECK(detail::isWindowsBatchFile(L"C:\\tools\\run.bat"));
    CHECK(detail::isWindowsBatchFile(L"C:\\tools\\RUN.CMD"));
    CHECK_FALSE(detail::isWindowsBatchFile(L"C:\\tools\\run.exe"));
    CHECK_FALSE(detail::isWindowsBatchFile(L"C:\\tools.bat\\run"));

    // Plain text once quoted: these are common in real file names.
    CHECK(detail::isSafeBatchArgument(L"C:\\data\\report (1) & notes^!.txt"));
    // Still interpreted by cmd.exe inside quotes.
    CHECK_FALSE(detail::isSafeBatchArgument(L"100%.txt"));
    CHECK_FALSE(detail::isSafeBatchArgument(L"say \"hi\""));
    CHECK_FALSE(detail::isSafeBatchArgument(L"two\nlines"));
}

TEST_CASE("Windows: a file name cannot inject a command into a batch script") {
    TempTree tree("exec_batch_script");
    const fs::path script =
        tree.makeFile("show.bat", "@echo off\r\n>\"%~dp0out.txt\" echo \"%~1\"\r\n");
    tree.makeFile("a&echo INJECTED.txt");
    const std::string target = (tree.root() / "a&echo INJECTED.txt").u8string();

    // Before the fix cmd.exe split the command line at '&': the script saw
    // "...\a" and a second command echoed "INJECTED.txt".
    const auto ran = runExecPerMatch({script.u8string()}, {target});
    CHECK(ran.ran == 1);
    CHECK(ran.failures.empty());
    std::ifstream written(tree.root() / "out.txt");
    std::string line;
    REQUIRE(std::getline(written, line));
    CHECK(line == "\"" + target + "\"");

    // % would still be expanded inside quotes, so the run is refused.
    const auto refused = runExecPerMatch({script.u8string()}, {"100%PATH%.txt"});
    CHECK(refused.ran == 0);
    REQUIRE(refused.failures.size() == 1);
    CHECK(refused.failures[0].find("refusing") != std::string::npos);
}

#endif
