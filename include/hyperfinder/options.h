#ifndef HYPERFINDER_OPTIONS_H
#define HYPERFINDER_OPTIONS_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace hyperfinder {

// Value for Options::max_depth meaning "no limit". Chosen over 0 because 0 is
// a meaningful depth: it means "only the entries directly inside the root".
constexpr std::size_t kUnlimitedDepth = static_cast<std::size_t>(-1);

// When to emit ANSI colour escapes.
enum class ColorMode {
    Auto,    // only when stdout is a terminal, and not disabled by NO_COLOR
    Always,  // even when stdout is a pipe
    Never,
};

// How the query is matched against a file name.
enum class MatchMode {
    Substring,  // default: the query is a literal substring
    Glob,       // the query is a shell-style glob (* and ? wildcards)
    Regex,      // the query is an ECMAScript regular expression, matched against
                // the file name (not the full path)
};

// How matches are written to stdout.
enum class OutputFormat {
    Lines,   // one path (or "path:line:text") per line, the default
    Json,    // one JSON object per line (NDJSON)
    Print0,  // NUL-terminated records, for xargs -0 and friends
};

// What order the results come out in. Path is the historic default:
// lexicographic, deterministic whatever order the worker threads finished in.
// Size and Mtime need every match, so the scan cannot stop early and
// --max-results truncates after the sort (top-N semantics).
enum class SortMode {
    Path,   // ascending lexicographic by path (the default)
    Size,   // largest file first
    Mtime,  // most recently modified first
};

// Everything the command line can change, in the form the core library needs.
//
// Deliberately a plain aggregate with no parsing, no I/O and no OS calls: the
// command-line layer fills it in, tests can build one by hand, and the search
// code never has to know that a command line exists.
struct Options {
    // Substring / glob / regex to look for in file names, depending on match_mode.
    std::string query;

    // How `query` is interpreted.
    MatchMode match_mode = MatchMode::Substring;

    // Directory to search, as UTF-8.
    std::string root = ".";

    // 0 means "one worker per hardware thread".
    std::size_t threads = 0;

    // ASCII-only case folding: see the note in match.h.
    bool ignore_case = true;

    // How many directory levels to descend. The root itself is level 0, so 0
    // reports the entries directly inside the root and descends no further,
    // 1 also descends into each first-level subdirectory, and so on.
    // kUnlimitedDepth (the default) means no limit.
    std::size_t max_depth = kUnlimitedDepth;

    // Stop the scan once this many files have matched. 0 means "no limit", the
    // default. The walk checks the flag cooperatively between entries, so a
    // limit over a huge tree ends the scan early instead of scanning everything
    // and truncating afterwards.
    std::size_t max_results = 0;

    // Glob patterns matched against the entry name. A matching directory is not
    // descended into; a matching file is not reported.
    std::vector<std::string> exclude;

    // Which entry kinds are reported, as a set of characters: f (regular
    // files), d (directories), l (links). Empty means the historic default,
    // files only. Name filters apply to every reported kind; size, time and
    // content filters are file concepts and only ever select regular files.
    // Descending into a directory is independent of reporting it.
    std::string types;

    // File extensions, normalised to a leading dot and lower case. Empty means
    // "any". Only the last extension of a name is considered.
    std::vector<std::string> extensions;

    // Hidden entries are skipped unless this is set.
    bool include_hidden = false;

    // File size bounds in bytes, inclusive. The defaults are unbounded: 0 and
    // the largest representable size.
    std::uintmax_t min_size = 0;
    std::uintmax_t max_size = std::numeric_limits<std::uintmax_t>::max();

    // Only report files whose modification time is at or after the cutoff.
    // When newer_than_date is a non-empty ISO "YYYY-MM-DD", the cutoff is local
    // midnight of that day; otherwise it is `newer_than` seconds before the
    // search starts.
    bool newer_than_enabled = false;
    std::chrono::seconds newer_than{0};
    std::string newer_than_date;

    // The other side of the window: only report files whose modification time
    // is strictly before the cutoff, so --newer-than X and --older-than X split
    // the files between them without overlap. The cutoff is resolved the same
    // way as newer_than: local midnight of older_than_date when it is set,
    // otherwise `older_than` seconds before the search starts.
    bool older_than_enabled = false;
    std::chrono::seconds older_than{0};
    std::string older_than_date;

    // Honour .gitignore files the way git does: those inside the tree, those
    // between the repository root and the search root, and the repository's
    // .git/info/exclude. The .git directory itself is never entered. Off by
    // default, so a plain search keeps reporting everything.
    bool respect_gitignore = false;

    // Follow directory links. Off by default, because a cycle would otherwise
    // make the scan run forever.
    bool follow_symlinks = false;

    // When non-empty, a file is only reported if its contents contain this
    // literal text. Name filters still apply first. The search is byte-wise and
    // ASCII-case-insensitive when ignore_case is set; UTF-8 sequences are never
    // split. Empty disables the content search.
    std::string content;

    // Files larger than this are not content-searched, in bytes. Keeps a stray
    // multi-gigabyte log from stalling the scan. Default 16 MiB.
    std::uintmax_t content_max_size = 16ull * 1024ull * 1024ull;

    // Report absolute paths. The search root is resolved once, so every path
    // under it comes out absolute without converting per result.
    bool absolute_path = false;

    // What order results are reported in. Size and mtime come from the
    // enumerator when it provides them (Windows), from the filters when they
    // already stat a file, and otherwise from one stat per match - never per
    // scanned file. Links and directories carry no observed attributes on
    // POSIX, so among themselves they fall back to the path order.
    SortMode sort_mode = SortMode::Path;

    // Print only the number of matches.
    bool count_only = false;

    // Print nothing at all and answer through the exit code only. Mutually
    // exclusive with the output options, and the walk stops after the first
    // match unless max_results says otherwise.
    bool quiet = false;

    // The command --exec runs once per match, split into tokens the way the
    // user wrote them: every "{}" becomes the path, and a template without one
    // gets the path appended. Empty disables the feature. The command is
    // spawned directly, never through a shell.
    std::vector<std::string> exec;

    // The batch twin of exec: the command runs ONCE with every path on its
    // command line. A token that is exactly "{}" becomes one argument per
    // path; a token that only contains "{}" gets the paths joined by single
    // spaces; a template without "{}" gets the paths appended. Empty disables
    // the feature, and it is mutually exclusive with exec.
    std::vector<std::string> exec_batch;

    // How matches are written to stdout.
    OutputFormat output_format = OutputFormat::Lines;

    ColorMode color = ColorMode::Auto;
};

}  // namespace hyperfinder

#endif  // HYPERFINDER_OPTIONS_H
