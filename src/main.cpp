#include <cstddef>
#include <exception>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include <hyperfinder/cli.h>
#include <hyperfinder/exec_runner.h>
#include <hyperfinder/file_searcher.h>

#include "output.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

int run(const std::vector<std::string>& args) {
    hyperfinder::prepareConsole();

    const hyperfinder::ParseResult parsed = hyperfinder::parseArguments(args);
    if (!parsed.should_run) {
        // Help and version go to stdout, usage errors to stderr; parsing
        // already decided which buffer is filled.
        std::cout << parsed.stdout_text;
        std::cout.flush();
        std::cerr << parsed.stderr_text;
        std::cerr.flush();
        return parsed.exit_code;
    }

    try {
        hyperfinder::FileSearcher searcher(parsed.options);
        searcher.search();

        const hyperfinder::SearchStats stats = searcher.stats();
        // In content mode a "match" is a matching line; otherwise it is a file.
        const bool content_mode = !parsed.options.content.empty();
        const std::size_t count =
            content_mode ? searcher.contentMatches().size() : searcher.results().size();

        // --quiet is a probe: the exit code is the whole answer, so nothing is
        // written to either stream.
        if (parsed.options.quiet) return count == 0 ? 1 : 0;

        // --exec and --exec-batch turn the results into actions: the match
        // list stays off stdout, because the commands own it, while the
        // summary and the failure reports keep the usual stderr lane. In
        // content mode a command acts on matching files - once per file, not
        // once per matching line.
        if (!parsed.options.exec.empty() || !parsed.options.exec_batch.empty()) {
            std::vector<std::string> paths;
            if (content_mode) {
                std::set<std::string> seen;
                for (const hyperfinder::ContentMatch& match : searcher.contentMatches())
                    if (seen.insert(match.path).second) paths.push_back(match.path);
            } else {
                paths = searcher.results();
            }

            const hyperfinder::ExecResult executed =
                parsed.options.exec_batch.empty()
                    ? hyperfinder::runExecPerMatch(parsed.options.exec, paths)
                    : hyperfinder::runExecBatch(parsed.options.exec_batch, paths);

            hyperfinder::writeSummary(stats, count);
            for (const std::string& failure : executed.failures)
                std::cerr << "hyperfinder: " << failure << '\n';
            // A failed command is a real failure even though the search found
            // things: scripts must be able to tell the two apart.
            if (!executed.failures.empty()) return 2;
            return count == 0 ? 1 : 0;
        }

        if (parsed.options.count_only) {
            std::cout << count << '\n';
            std::cout.flush();
        } else if (parsed.options.output_format == hyperfinder::OutputFormat::Json) {
            hyperfinder::writeJsonMatches(searcher.results(), searcher.contentMatches(),
                                          content_mode);
        } else if (parsed.options.output_format == hyperfinder::OutputFormat::Print0) {
            hyperfinder::writePrint0Matches(searcher.results(), searcher.contentMatches(),
                                            content_mode);
        } else if (content_mode) {
            hyperfinder::writeContentMatches(searcher.contentMatches(), parsed.options,
                                             hyperfinder::resolveColor(parsed.options.color));
        } else {
            hyperfinder::writeMatches(searcher.results(), parsed.options,
                                      hyperfinder::resolveColor(parsed.options.color));
        }

        hyperfinder::writeSummary(stats, count);

        // 1 means "the search ran and found nothing", which is not an error.
        return count == 0 ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 2;
    }
}

}  // namespace

#if defined(_WIN32)

namespace {

// Windows hands the process UTF-16, and the narrow argv the C runtime builds is
// encoded in the ANSI code page, which cannot represent a Persian name. Take
// the wide command line and convert it to UTF-8 instead, so every argument
// survives, and so the rest of the program only ever deals with UTF-8.
std::string wideToUtf8(const wchar_t* text) {
    const int length = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return {};

    std::string result(static_cast<std::size_t>(length), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
    result.resize(static_cast<std::size_t>(length - 1));  // drop the terminator
    return result;
}

}  // namespace

int main() {
    int argc = 0;
    wchar_t** argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);

    std::vector<std::string> args;
    if (argv != nullptr) {
        args.reserve(static_cast<std::size_t>(argc));
        for (int i = 0; i < argc; ++i)
            args.push_back(wideToUtf8(argv[i]));
        ::LocalFree(argv);
    }
    if (args.empty()) args.emplace_back("hyperfinder");

    return run(args);
}

#else

int main(int argc, char* argv[]) {
    return run(std::vector<std::string>(argv, argv + argc));
}

#endif
