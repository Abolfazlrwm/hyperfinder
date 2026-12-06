#ifndef HYPERFINDER_EXEC_RUNNER_H
#define HYPERFINDER_EXEC_RUNNER_H

#include <cstddef>
#include <string>
#include <vector>

namespace hyperfinder {

// What --exec produced. `ran` counts the processes that were actually spawned;
// every failure gets one human-readable line, formatted by the runner but
// never printed by it - the executable decides where output goes, the same
// split the searcher keeps for its own results.
struct ExecResult {
    std::size_t ran = 0;
    std::vector<std::string> failures;
};

// Runs `command_template` once per path, in order, replacing every "{}" with
// the path (a template without the placeholder gets the path appended, xargs
// style). An empty template runs nothing.
//
// The program is spawned directly - posix_spawnp on Unix, CreateProcessW on
// Windows - and never through a shell, so a path such as "x; rm -rf ~" stays
// one argument instead of becoming a second command. The program name is
// looked up on PATH the way a shell would; everything after it is passed
// through untouched. A failing or missing command is collected into
// `failures` and does not stop the remaining runs.
//
// Windows specifics: a bare program name is resolved against PATH (with the
// PATHEXT extensions) and then the system directories, but never against the
// current directory, so a planted executable cannot shadow the real one. A
// .bat or .cmd target runs through cmd.exe with every argument quoted, and an
// argument cmd.exe would still interpret (%, a quote, a line break) makes
// that run fail instead of reaching the interpreter.
ExecResult runExecPerMatch(const std::vector<std::string>& command_template,
                           const std::vector<std::string>& paths);

// Runs `command_template` ONCE with every path at hand. A token that is
// exactly "{}" fans out into one argument per path; a token that only
// contains "{}" gets the paths joined by single spaces (textually, so paths
// with spaces blur together there - the exact-token form is the precise one);
// a template without "{}" gets the paths appended, xargs style. Nothing runs
// when `paths` is empty.
//
// The spawn contract is the same as runExecPerMatch: no shell, PATH lookup
// for the program itself, failures collected rather than thrown. Because
// there is a single run, one failing exit means one recorded failure.
ExecResult runExecBatch(const std::vector<std::string>& command_template,
                        const std::vector<std::string>& paths);

#if defined(_WIN32)
// Implementation details of the Windows runner, exposed for the tests.
namespace detail {

// The full path CreateProcessW should start for `program`, or an empty string
// when it cannot be found. See runExecPerMatch for the search order.
std::wstring resolveWindowsProgram(const std::wstring& program);

// True for a .bat or .cmd file, which Windows can only run through cmd.exe.
bool isWindowsBatchFile(const std::wstring& program);

// True when `argument` can be handed to a batch script, quoted, without
// cmd.exe interpreting any part of it.
bool isSafeBatchArgument(const std::wstring& argument);

}  // namespace detail
#endif

}  // namespace hyperfinder

#endif  // HYPERFINDER_EXEC_RUNNER_H
