#include "doctest/doctest.h"

#include <hyperfinder/exec_runner.h>
#include "temp_tree.hpp"

#include <filesystem>
#include <string>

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
