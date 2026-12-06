#include <hyperfinder/cli.h>

#include <hyperfinder/match.h>

#include <CLI/CLI.hpp>

#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Provided by CMake from the project version. The fallback keeps the file
// compilable on its own (an editor's clangd, for instance).
#ifndef HYPERFINDER_VERSION
#define HYPERFINDER_VERSION "0.0.0"
#endif

namespace hyperfinder {
namespace {

constexpr const char* kDescription =
    "Multi-threaded file finder. Walks a directory tree and reports every file "
    "whose name matches the given pattern (a substring by default; --glob or "
    "--regex for other kinds).";

constexpr const char* kFooter =
    "Output: matching paths are written to stdout, one per line, and nothing "
    "else. The summary, warnings and errors go to stderr, so the results can be "
    "piped or redirected without filtering.\n"
    "Exit codes: 0 = at least one match, 1 = no match, 2 = error.";

// Upper bound on -j. ThreadPool would happily start 100000 threads, which
// never finishes and looks like a hang; reject it as a usage error instead.
constexpr std::size_t kMaxThreads = 1024;

ParseResult usageError(std::string message) {
    ParseResult result;
    result.exit_code = 2;
    result.stderr_text = std::move(message);
    result.stderr_text += "\nTry 'hyperfinder --help' for more information.\n";
    return result;
}

// CLI11's help emits a bare usage line and can leave two blank lines around it.
// Add the "Usage:" label and collapse any run of blank lines to a single one, so
// the output has the shape people expect from a command-line tool.
std::string tidyHelp(std::string help) {
    // Collapse a run of three or more newlines (two or more blank lines) into
    // exactly two, which is one blank line.
    std::string collapsed;
    collapsed.reserve(help.size());
    int newlines = 0;
    for (const char c : help) {
        if (c == '\n') {
            ++newlines;
            if (newlines <= 2) collapsed += c;
        } else {
            newlines = 0;
            collapsed += c;
        }
    }

    // Prefix the usage line with "Usage: " unless it already carries a label.
    const std::size_t options_position = collapsed.find("[OPTIONS]");
    if (options_position != std::string::npos) {
        const std::size_t previous = collapsed.rfind('\n', options_position);
        const std::size_t line_start = previous == std::string::npos ? 0 : previous + 1;
        const std::string_view line(collapsed.data() + line_start, options_position - line_start);
        if (line.find("Usage:") == std::string_view::npos) {
            collapsed.insert(line_start, "Usage: ");
        }
    }
    return collapsed;
}

// Parses --color=auto|always|never into a ColorMode. Returns an empty string
// on success, an error message otherwise.
std::string parseColorMode(const std::string& value, ColorMode& out) {
    if (value == "auto") {
        out = ColorMode::Auto;
    } else if (value == "always") {
        out = ColorMode::Always;
    } else if (value == "never") {
        out = ColorMode::Never;
    } else {
        return "--color must be auto, always, or never (got '" + value + "')";
    }
    return {};
}

// Parses a byte size such as "0", "512", "10k", "5M" or "2G". Units are
// decimal (1k = 1000), matching how disk sizes are usually quoted. An optional
// trailing "b" is accepted ("10kb"). Returns an empty string on success, an
// error message otherwise.
std::string parseSize(const std::string& text, std::uintmax_t& out) {
    if (text.empty()) return "--min-size/--max-size must not be empty";

    std::uintmax_t value = 0;
    std::size_t i = 0;
    bool any_digit = false;
    for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i) {
        any_digit = true;
        const std::uintmax_t digit = static_cast<std::uintmax_t>(text[i] - '0');
        if (value > (std::numeric_limits<std::uintmax_t>::max() - digit) / 10) {
            return "size '" + text + "' is too large";
        }
        value = value * 10 + digit;
    }
    if (!any_digit) return "size '" + text + "' must start with a number";

    std::uintmax_t multiplier = 1;
    if (i < text.size()) {
        const char suffix = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
        if (suffix == 'k') {
            multiplier = 1000ull;
        } else if (suffix == 'm') {
            multiplier = 1000ull * 1000ull;
        } else if (suffix == 'g') {
            multiplier = 1000ull * 1000ull * 1000ull;
        } else {
            return "size '" + text + "' has an unknown suffix (use k, M or G)";
        }
        ++i;
        if (i < text.size() && (text[i] == 'b' || text[i] == 'B')) ++i;
    }
    if (i != text.size()) return "size '" + text + "' has trailing characters";

    if (value != 0 && value > std::numeric_limits<std::uintmax_t>::max() / multiplier) {
        return "size '" + text + "' is too large";
    }
    out = value * multiplier;
    return {};
}

// Parses --newer-than and --older-than (`flag` names the option in the
// messages). Accepts a duration (digits plus one of s, m, h, d, w) or an ISO
// date (YYYY-MM-DD). The date is only range-checked here; the searcher does the
// exact calendar validation when it resolves the cutoff.
std::string parseTimeBound(const std::string& flag, const std::string& text, bool& enabled,
                           std::chrono::seconds& window, std::string& date) {
    if (text.size() == 10 && text[4] == '-' && text[7] == '-') {
        int year = 0;
        int month = 0;
        int day = 0;
        const auto digits = [](const std::string& s, std::size_t offset, std::size_t count,
                               int& value) {
            value = 0;
            for (std::size_t i = 0; i < count; ++i) {
                const char c = s[offset + i];
                if (c < '0' || c > '9') return false;
                value = value * 10 + (c - '0');
            }
            return true;
        };
        if (digits(text, 0, 4, year) && digits(text, 5, 2, month) && digits(text, 8, 2, day) &&
            month >= 1 && month <= 12 && day >= 1 && day <= 31) {
            enabled = true;
            date = text;
            return {};
        }
        return flag + " '" + text + "' is not a valid date (expected YYYY-MM-DD)";
    }

    std::uintmax_t value = 0;
    std::size_t i = 0;
    bool any_digit = false;
    for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i) {
        any_digit = true;
        const std::uintmax_t digit = static_cast<std::uintmax_t>(text[i] - '0');
        if (value > (std::numeric_limits<std::uintmax_t>::max() - digit) / 10) {
            return flag + " '" + text + "' is too large";
        }
        value = value * 10 + digit;
    }
    if (!any_digit || i + 1 != text.size()) {
        return flag + " must be a duration (7d, 12h, 30m) or a date (YYYY-MM-DD)";
    }

    std::uintmax_t seconds_per_unit = 0;
    switch (text[i]) {
        case 's':
            seconds_per_unit = 1;
            break;
        case 'm':
            seconds_per_unit = 60;
            break;
        case 'h':
            seconds_per_unit = 60 * 60;
            break;
        case 'd':
            seconds_per_unit = 24 * 60 * 60;
            break;
        case 'w':
            seconds_per_unit = 7 * 24 * 60 * 60;
            break;
        default:
            return flag + " unit must be one of s, m, h, d, w (got '" + std::string(1, text[i]) +
                   "')";
    }
    if (value >
        static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max()) / seconds_per_unit) {
        return flag + " '" + text + "' is too large";
    }
    enabled = true;
    window = std::chrono::seconds(static_cast<std::int64_t>(value * seconds_per_unit));
    return {};
}

}  // namespace

ParseResult parseArguments(const std::vector<std::string>& args) {
    // CLI11 wants argv-style input with the program name at index 0, which is
    // also what keeps the usage line and error messages correct.
    std::vector<std::string> owned = args;
    if (owned.empty()) owned.emplace_back("hyperfinder");

    // Everything after --exec or --exec-batch is the command, verbatim. CLI11
    // cannot express that: its greedy vector option stops at the first token
    // that looks like an option, so "--exec ls -la" and "--exec-batch git
    // --no-pager log" used to fail with "-la was not expected". The command is
    // therefore cut off before CLI11 sees the line. A "--" ends the option
    // section, so "-- --exec" still searches for a file named "--exec".
    std::vector<std::string> exec_command;
    std::vector<std::string> exec_batch_command;
    const char* runner_flag = nullptr;
    for (std::size_t i = 1; i < owned.size(); ++i) {
        const std::string& token = owned[i];
        if (token == "--") break;
        const bool is_exec = token == "--exec" || token.rfind("--exec=", 0) == 0;
        const bool is_batch = token == "--exec-batch" || token.rfind("--exec-batch=", 0) == 0;
        if (!is_exec && !is_batch) continue;

        std::vector<std::string>& command = is_batch ? exec_batch_command : exec_command;
        runner_flag = is_batch ? "--exec-batch" : "--exec";
        const std::size_t equals = token.find('=');
        if (equals != std::string::npos) command.push_back(token.substr(equals + 1));
        command.insert(command.end(), owned.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                       owned.end());
        owned.resize(i);
        break;
    }
    if (runner_flag != nullptr) {
        const std::vector<std::string>& command =
            exec_command.empty() ? exec_batch_command : exec_command;
        if (command.empty() || command.front().empty()) {
            return usageError(std::string(runner_flag) +
                              " needs a command to run, e.g. --exec wc -l {}");
        }
        // The two runners in one invocation can only be a mistake: each has
        // its own semantics for a failing command, so a script could not
        // tell them apart.
        for (const std::string& token : command) {
            if (token == "--exec" || token == "--exec-batch") {
                return usageError(
                    "--exec and --exec-batch are two different runners; use one per invocation");
            }
        }
    }

    CLI::App app{kDescription, "hyperfinder"};
    app.footer(kFooter);
    app.set_version_flag("--version", std::string("hyperfinder ") + HYPERFINDER_VERSION);
    // CLI11 accepts /option as an alias for --option on Windows by default.
    // hyperfinder never documented that, and it made every argument starting
    // with a slash unusable there: a root such as /data, or the /c that
    // "--exec cmd /c ..." passes to cmd.exe.
    app.allow_windows_style_options(false);

    std::string query;
    std::string root = ".";
    // Positionals are resolved after parsing: a single value is the name query
    // normally, but the directory to search when --content is used.
    std::vector<std::string> positional;
    std::size_t threads = 0;
    bool ignore_case_flag = false;
    bool case_sensitive_flag = false;
    bool glob_flag = false;
    bool regex_flag = false;
    std::size_t max_depth = kUnlimitedDepth;
    std::size_t max_results = 0;
    bool absolute_flag = false;
    std::string type_str;
    std::string sort_str;
    bool quiet_flag = false;
    std::vector<std::string> exec_template;
    std::vector<std::string> exec_batch_template;
    std::vector<std::string> exclude;
    std::vector<std::string> extensions;
    bool include_hidden = false;
    bool respect_gitignore = false;
    bool follow_symlinks = false;
    bool count_only = false;
    bool no_color = false;
    bool json_flag = false;
    bool print0_flag = false;
    std::string color_str = "auto";
    std::string min_size_str;
    std::string max_size_str;
    std::string newer_than_str;
    std::string older_than_str;
    std::string content;
    std::string content_max_size_str;

    // Positionals: [NAME-QUERY] [PATH]. With --content a single positional is
    // the PATH to search, because the name query is usually omitted then.
    app.add_option("args", positional, "NAME-QUERY [PATH], or just [PATH] with --content");

    auto* threads_option =
        app.add_option("-j,--threads", threads, "Worker threads; 0 means one per hardware thread");
    threads_option->capture_default_str();

    // -i is the default, so it exists only so that a script can state its
    // intent. The two flags contradict each other and CLI11 rejects the pair.
    auto* ignore_case_option =
        app.add_flag("-i,--ignore-case", ignore_case_flag, "Match case-insensitively (default)");
    auto* case_sensitive_option =
        app.add_flag("--case-sensitive", case_sensitive_flag, "Match case-sensitively");
    ignore_case_option->excludes(case_sensitive_option);
    case_sensitive_option->excludes(ignore_case_option);

    // The query can be a substring (default), a glob, or a regex, but never two
    // at once; the two flags reject each other.
    auto* glob_option = app.add_flag(
        "--glob", glob_flag, "Treat the query as a glob (* and ? wildcards), not a substring");
    auto* regex_option =
        app.add_flag("--regex", regex_flag,
                     "Treat the query as a regular expression (matched against the file name)");
    glob_option->excludes(regex_option);
    regex_option->excludes(glob_option);

    app.add_option("--max-depth", max_depth,
                   "Levels of directories to descend; 0 = the entries directly inside the "
                   "root only (default: unlimited)");

    // Cooperative early exit, not a post-hoc truncation: the walk stops
    // spending work the moment the limit is reached.
    auto* max_results_option = app.add_option(
        "--max-results", max_results, "Stop after this many matches; 0 means no limit (default)");
    max_results_option->capture_default_str();

    // expected(1) makes the option take exactly one value per occurrence,
    // instead of greedily swallowing the query and the path that follow it.
    // allow_extra_args(false) is required on top: CLI11 turns it on by default
    // for vector options and it overrides the expected count, which is how
    // "--ext log ." used to eat the positional too. TakeAll then keeps every
    // occurrence instead of rejecting the second one.
    app.add_option("--exclude", exclude,
                   "Glob pattern to exclude (matched against entry name); repeatable")
        ->expected(1)
        ->allow_extra_args(false)
        ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll);

    app.add_option("--ext", extensions,
                   "File extension to keep (with or without dot); repeatable; empty = any")
        ->expected(1)
        ->allow_extra_args(false)
        ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll);

    app.add_flag("--hidden", include_hidden,
                 "Descend into hidden directories and report hidden files");

    app.add_flag("--gitignore", respect_gitignore,
                 "Skip what .gitignore files, .git/info/exclude and the repository's .git hide, "
                 "the way git does");

    app.add_option("--min-size", min_size_str,
                   "Minimum file size in bytes; accepts a k, M or G suffix (e.g. 10k, 5M)");
    app.add_option("--max-size", max_size_str,
                   "Maximum file size in bytes; accepts a k, M or G suffix (e.g. 10k, 5M)");
    app.add_option("--newer-than", newer_than_str,
                   "Only files modified within a window (7d, 12h, 30m) or on/after a date "
                   "(YYYY-MM-DD)");
    app.add_option("--older-than", older_than_str,
                   "Only files last modified longer ago than a window (30d, 12h) or before a "
                   "date (YYYY-MM-DD)");

    app.add_option("--content", content,
                   "Only report files whose contents contain this literal text");
    app.add_option("--content-max-size", content_max_size_str,
                   "Skip content search in files larger than this (default 16M)");

    app.add_flag("--follow-symlinks", follow_symlinks,
                 "Follow directory symlinks (cycles are detected and skipped)");

    app.add_flag("--absolute", absolute_flag,
                 "Print absolute paths instead of paths under the search root");

    // --type takes find-style combined kinds: "--type fd" searches files and
    // directories. A plain string keeps the query and the path after it
    // positional - a repeatable vector option would swallow them.
    app.add_option("--type", type_str,
                   "Only report entries of these kinds: any combination of f (files), "
                   "d (directories) and l (links); default is f");

    app.add_flag("--quiet", quiet_flag,
                 "Print nothing; the exit code tells whether anything matched");

    app.add_flag("--count", count_only, "Print only the number of matches to stdout");

    // Machine-readable output. The two formats are mutually exclusive: NDJSON is
    // newline-delimited and --print0 is NUL-delimited.
    auto* json_option =
        app.add_flag("--json", json_flag, "Write one JSON object per line (NDJSON)");
    auto* print0_option = app.add_flag(
        "--print0", print0_flag, "Terminate records with NUL instead of a newline (for xargs -0)");
    json_option->excludes(print0_option);
    print0_option->excludes(json_option);

    // --sort orders the listing. The choice is validated here because only
    // size and mtime exist; empty keeps the default path order.
    app.add_option("--sort", sort_str,
                   "Order results by size (largest first) or mtime (newest first); "
                   "ties fall back to path order")
        ->check(CLI::IsMember(std::vector<std::string>{"size", "mtime"}));

    // --exec and --exec-batch are registered for --help only: the tokens
    // after them were cut off above and never reach CLI11. Everything after
    // the flag belongs to the command, which is why every other option and
    // the query have to come first (the same contract fd has).
    app.add_option("--exec", exec_template,
                   "Run this command for every match; {} becomes the path (appended when "
                   "absent); put it last - everything after it is the command");

    app.add_option("--exec-batch", exec_batch_template,
                   "Run this command once with every match; a token that is just {} becomes one "
                   "argument per path (appended when absent); put it last");

    auto* no_color_option =
        app.add_flag("--no-color", no_color, "Disable colour output (same as --color=never)");
    auto* color_option =
        app.add_option("--color", color_str, "When to colour output: auto, always, or never")
            ->capture_default_str();
    no_color_option->excludes(color_option);

    std::vector<const char*> argv;
    argv.reserve(owned.size());
    for (const std::string& arg : owned)
        argv.push_back(arg.c_str());

    try {
        app.parse(static_cast<int>(argv.size()), argv.data());
    } catch (const CLI::CallForAllHelp&) {
        ParseResult result;
        result.stdout_text = tidyHelp(app.help());
        return result;
    } catch (const CLI::CallForHelp&) {
        ParseResult result;
        result.stdout_text = tidyHelp(app.help());
        return result;
    } catch (const CLI::CallForVersion& version) {
        ParseResult result;
        result.stdout_text = std::string(version.what()) + "\n";
        return result;
    } catch (const CLI::ParseError& error) {
        return usageError(error.what());
    }
    exec_template = std::move(exec_command);
    exec_batch_template = std::move(exec_batch_command);

    // Resolve positionals: at most two, [NAME-QUERY] [PATH].
    if (positional.size() > 2) {
        return usageError("too many arguments");
    }
    if (!content.empty()) {
        // Content mode: one positional is the directory to search; two are an
        // optional name query followed by the path.
        if (positional.size() == 1) {
            root = positional[0];
        } else if (positional.size() == 2) {
            query = positional[0];
            root = positional[1];
        }
    } else {
        if (positional.size() >= 1) query = positional[0];
        if (positional.size() == 2) root = positional[1];
    }

    if (threads > kMaxThreads) {
        return usageError("-j/--threads must be between 0 and " + std::to_string(kMaxThreads) +
                          " (got " + std::to_string(threads) + ")");
    }

    // Either a name query or --content must be present.
    if (query.empty() && content.empty()) {
        return usageError("a name query or --content is required");
    }

    // --count prints a bare number, so it contradicts both record formats.
    if (count_only && (json_flag || print0_flag)) {
        return usageError("--count cannot be combined with --json or --print0");
    }

    // Resolve the colour mode. --no-color wins over --color because it is the
    // explicit "off" switch; the two are also mutually exclusive via CLI11.
    ColorMode color_mode = ColorMode::Auto;
    if (no_color) {
        color_mode = ColorMode::Never;
    } else {
        const std::string error = parseColorMode(color_str, color_mode);
        if (!error.empty()) return usageError(error);
    }

    // Size bounds. The defaults are unbounded; --min-size/--max-size narrow them.
    std::uintmax_t min_size = 0;
    std::uintmax_t max_size = std::numeric_limits<std::uintmax_t>::max();
    if (!min_size_str.empty()) {
        const std::string error = parseSize(min_size_str, min_size);
        if (!error.empty()) return usageError(error);
    }
    if (!max_size_str.empty()) {
        const std::string error = parseSize(max_size_str, max_size);
        if (!error.empty()) return usageError(error);
    }
    if (min_size > max_size) {
        return usageError("--min-size (" + min_size_str + ") is larger than --max-size (" +
                          max_size_str + ")");
    }

    // --newer-than: a relative window or an absolute date.
    bool newer_than_enabled = false;
    std::chrono::seconds newer_than{0};
    std::string newer_than_date;
    if (!newer_than_str.empty()) {
        const std::string error = parseTimeBound("--newer-than", newer_than_str, newer_than_enabled,
                                                 newer_than, newer_than_date);
        if (!error.empty()) return usageError(error);
    }

    // --older-than: the same two spellings, bounding the other side.
    bool older_than_enabled = false;
    std::chrono::seconds older_than{0};
    std::string older_than_date;
    if (!older_than_str.empty()) {
        const std::string error = parseTimeBound("--older-than", older_than_str, older_than_enabled,
                                                 older_than, older_than_date);
        if (!error.empty()) return usageError(error);
    }
    // Two relative windows can be compared right here: --newer-than 7d with
    // --older-than 30d asks for files both younger than a week and older
    // than a month. Windows mixed with dates are checked by the searcher,
    // once both cutoffs are resolved to the same clock.
    if (newer_than_enabled && older_than_enabled && newer_than_date.empty() &&
        older_than_date.empty() && older_than >= newer_than) {
        return usageError("--older-than " + older_than_str + " and --newer-than " + newer_than_str +
                          " leave no time window between them");
    }

    // Content-search size cap. 16 MiB unless overridden.
    std::uintmax_t content_max_size = 16ull * 1024ull * 1024ull;
    if (!content_max_size_str.empty()) {
        const std::string error = parseSize(content_max_size_str, content_max_size);
        if (!error.empty()) return usageError(error);
    }

    ParseResult result;
    result.should_run = true;

    // --type takes find-style combined kinds: "fd" searches files and
    // directories. Any other character is a typo, not a silent no-op that
    // changes the results behind the user's back; duplicates are harmless.
    std::string types;
    for (const char wanted : type_str) {
        if (std::string_view("fdl").find(wanted) == std::string_view::npos) {
            return usageError(std::string("--type must be a combination of f (files), ") +
                              "d (directories) and l (links); got '" + type_str + "'");
        }
        if (types.find(wanted) == std::string::npos) types.push_back(wanted);
    }

    // A quiet run prints nothing at all, so the output options have nothing to
    // do and only make the invocation lie about what will happen.
    if (quiet_flag && (count_only || json_flag || print0_flag)) {
        return usageError(
            "--quiet prints nothing; it cannot be combined with --count, --json or --print0");
    }

    // --sort orders file listings; --content reports lines grouped by path,
    // and the two orderings do not compose.
    if (!sort_str.empty() && !content.empty()) {
        return usageError("--sort orders file names; --content reports matching lines, so the two "
                          "do not mix");
    }

    // --exec and --exec-batch replace the match list with actions: the output
    // options would print results the commands have already consumed, and
    // --quiet would silence exactly the feedback a failing command needs.
    const bool has_exec = !exec_template.empty();
    const bool has_exec_batch = !exec_batch_template.empty();
    if ((has_exec || has_exec_batch) && (count_only || json_flag || print0_flag || quiet_flag)) {
        return usageError(
            "--exec and --exec-batch run commands instead of printing matches; they cannot be "
            "combined with --count, --json, --print0 or --quiet");
    }
    if (has_exec && has_exec_batch) {
        return usageError(
            "--exec and --exec-batch are two different runners; use one per invocation");
    }

    result.options.query = std::move(query);
    result.options.root = std::move(root);
    result.options.threads = threads;
    result.options.ignore_case = !case_sensitive_flag;
    result.options.max_depth = max_depth;
    if (regex_flag) {
        result.options.match_mode = hyperfinder::MatchMode::Regex;
    } else if (glob_flag) {
        result.options.match_mode = hyperfinder::MatchMode::Glob;
    }
    result.options.exclude = std::move(exclude);

    // Normalise once here so the hot path only compares ready-made strings, and
    // drop empties: "--ext ''" would otherwise silently match nothing.
    for (const std::string& extension : extensions) {
        std::string normalised = normalizeExtension(extension);
        if (!normalised.empty()) result.options.extensions.push_back(std::move(normalised));
    }

    result.options.include_hidden = include_hidden;
    result.options.respect_gitignore = respect_gitignore;
    result.options.follow_symlinks = follow_symlinks;
    result.options.count_only = count_only;
    result.options.max_results = max_results;
    result.options.absolute_path = absolute_flag;
    result.options.types = std::move(types);
    // The IsMember check already restricted sort_str to size or mtime; empty
    // keeps the default path order.
    result.options.sort_mode =
        sort_str.empty()
            ? hyperfinder::SortMode::Path
            : (sort_str == "size" ? hyperfinder::SortMode::Size : hyperfinder::SortMode::Mtime);
    result.options.quiet = quiet_flag;
    result.options.exec = std::move(exec_template);
    result.options.exec_batch = std::move(exec_batch_template);
    // A quiet run stops after the first match: the exit code is the answer,
    // and there is no reason to keep walking a huge tree past it.
    if (quiet_flag && max_results == 0) result.options.max_results = 1;
    if (json_flag) {
        result.options.output_format = hyperfinder::OutputFormat::Json;
    } else if (print0_flag) {
        result.options.output_format = hyperfinder::OutputFormat::Print0;
    }
    result.options.min_size = min_size;
    result.options.max_size = max_size;
    result.options.newer_than_enabled = newer_than_enabled;
    result.options.newer_than = newer_than;
    result.options.newer_than_date = std::move(newer_than_date);
    result.options.older_than_enabled = older_than_enabled;
    result.options.older_than = older_than;
    result.options.older_than_date = std::move(older_than_date);
    result.options.content = std::move(content);
    result.options.content_max_size = content_max_size;
    result.options.color = color_mode;
    return result;
}

}  // namespace hyperfinder
