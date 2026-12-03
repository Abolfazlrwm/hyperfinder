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
// style).
//
// The program is spawned directly - posix_spawnp on Unix, CreateProcessW on
// Windows - and never through a shell, so a path such as "x; rm -rf ~" stays
// one argument instead of becoming a second command. The program name is
// looked up on PATH the way a shell would; everything after it is passed
// through untouched. A failing or missing command is collected into
// `failures` and does not stop the remaining runs.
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

}  // namespace hyperfinder

#endif  // HYPERFINDER_EXEC_RUNNER_H
