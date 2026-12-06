#ifndef HYPERFINDER_FILE_SEARCHER_H
#define HYPERFINDER_FILE_SEARCHER_H

#include <atomic>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <mutex>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <hyperfinder/ignore.h>
#include <hyperfinder/options.h>
#include <hyperfinder/thread_pool.h>

namespace hyperfinder {

namespace fs = std::filesystem;

// What the last search() actually looked at. Directories are counted
// separately from files so "files scanned" means regular files only.
struct SearchStats {
    std::uint64_t files_scanned = 0;
    std::uint64_t directories_scanned = 0;
    std::uint64_t paths_skipped = 0;

    // Wall-clock duration of the last search(), measured around the scan only.
    double elapsed_seconds = 0.0;
};

// One line of a file whose contents matched --content. `line` is 1-based and
// `text` is the line with a trailing CR removed and, if it is very long,
// truncated to a printable width (see the implementation).
struct ContentMatch {
    std::string path;
    std::size_t line = 0;
    std::string text;
};

#if defined(_WIN32)
// True when a Windows reparse tag marks a link - a symbolic link, a junction
// or a WSL link, which point at another entry - rather than a reparse point
// that is the file itself (an app execution alias, a dedup or cloud
// placeholder, a WOF-compressed file). Only the former are treated as links.
bool isLinkReparseTag(std::uint32_t tag) noexcept;
#endif

// Scans a directory tree and collects the paths that match.
//
// The class never writes to a stream. Everything it produces is returned
// through results() and stats(), which keeps the search testable without
// capturing stdout and lets the executable decide on formatting and colour.
class FileSearcher {
public:
    // The full configuration, as produced by the command-line layer.
    explicit FileSearcher(Options options);

    // Convenience overload for the common case; everything else keeps its
    // default.
    FileSearcher(const std::string& query, const fs::path& root);

    // Scans the tree and returns only after every spawned task has finished.
    // Throws if the root cannot be read or if a task failed unexpectedly.
    void search();

    // Matches from the last search(), sorted: lexicographically by default, or
    // by the attribute --sort chose (largest / newest first, path as the
    // tie-break). Safe to call once search() has returned; not safe to call
    // while a search is running.
    const std::vector<std::string>& results() const noexcept;

    // The matching lines from the last content search, sorted by path and then
    // by line number. Empty unless options.content was set.
    const std::vector<ContentMatch>& contentMatches() const noexcept;

    SearchStats stats() const;
    std::uint64_t getScannedCount() const;
    std::uint64_t getSkippedCount() const;

private:
    // The two attributes --sort can order by, kept parallel to the matches.
    // Links and directories carry zeros unless the enumerator supplied real
    // values, so among themselves they fall back to the path order.
    struct MatchMeta {
        std::uintmax_t size = 0;
        std::int64_t mtime_seconds = 0;
    };

    // What the directory enumerator learned about one entry.
    //
    // `name` and `full` are UTF-8 and only valid for the duration of the call
    // that receives this record: the Windows enumerator fills them from reused
    // buffers so a scan does not allocate two strings per entry.
    //
    // The type fields describe what the entry *is* after symlink resolution,
    // which is the enumerator's job because only it knows whether the entry was
    // a reparse point and whether --follow-symlinks was asked for.
    struct EntryRecord {
        std::string_view name;
        std::string_view full;
        bool directory = false;
        bool regular_file = false;
        bool link = false;
        bool hidden = false;
        // Which of `size` and `mtime_seconds` are already valid: the Windows
        // enumerator fills both from FindFirstFileExW, a filter observes the
        // one it stats, and --sort stats whatever is still missing. One flag
        // per attribute, because a size filter must not make a stale mtime
        // look observed.
        bool size_known = false;
        bool mtime_known = false;
        std::uintmax_t size = 0;
        std::int64_t mtime_seconds = 0;
    };

    // depth is the level of `path` itself: 0 for the root, 1 for its children.
    // `ignores` is the chain of ignore files in effect for `path`'s parent;
    // the directory's own .gitignore, if any, is added on top of it here.
    void scanDirectory(const fs::path& path, std::size_t depth, const IgnoreChain& ignores);

    // Enumerates one directory and hands every entry to considerEntry. There is
    // one implementation per platform: FindFirstFileExW on Windows, a
    // directory_iterator elsewhere. Both only decide *how to list* a directory;
    // what to do with an entry lives in considerEntry alone.
    void enumerateInto(const fs::path& path, std::size_t depth, const IgnoreChain& ignores,
                       std::vector<std::pair<std::string, MatchMeta>>& found);

    void submit(const fs::path& path, std::size_t depth, IgnoreChain ignores);

    // --gitignore: the chain for `directory` - `inherited` plus the
    // directory's own .gitignore when it has one with at least one rule.
    IgnoreChain withIgnoreFile(const fs::path& directory, const IgnoreChain& inherited) const;

    // --gitignore: the ignore files that apply to the search root from
    // outside the walk - .git/info/exclude and every .gitignore between the
    // repository root and the search root. Empty outside a repository.
    IgnoreChain ancestorIgnores() const;
    void recordError(std::exception_ptr error);
    bool nameMatches(std::string_view filename) const;

    // Applies the search rules to one entry: pruning, descending, counting and
    // collecting. Shared by the Windows and the POSIX enumerator so the two
    // cannot drift apart. `entry` is non-const because the attribute stats this
    // path takes (for the filters, or for --sort) are written back, so a later
    // consumer never repeats them.
    void considerEntry(EntryRecord& entry, std::size_t depth, const IgnoreChain& ignores,
                       std::vector<std::pair<std::string, MatchMeta>>& found);

    // Applies the --min-size/--max-size and --newer-than bounds to a regular
    // file. Each stat is only taken when the corresponding filter is active and
    // the enumerator did not already supply the value; the observed value is
    // written back into the record either way.
    bool passesSizeAndTime(EntryRecord& entry);

    // Orders the matches the way --sort asked: size largest first or mtime
    // newest first, with the path as the tie-break so the output stays
    // deterministic whatever order the workers finished in. Applied to both
    // vectors, which stay parallel.
    void sortMatchesByAttributes();

    // Reads `path` in chunks and appends one ContentMatch per matching line.
    // Runs on a pool thread; merges its results under results_mutex.
    void scanContent(const fs::path& path);

    // Enqueues scanContent(path) as its own pool task.
    void submitContent(const fs::path& path);

    // Returns true when `directory` was already reached during this search, and
    // records it otherwise. Only used with follow_symlinks, where a link can
    // point back at an ancestor.
    bool markVisited(const fs::path& directory);

    // Declared before the members that read it, because member initialisation
    // follows declaration order.
    Options options;

    // options.query, lower-cased once when ignore_case is on, so the hot path
    // does not re-fold the needle for every file.
    std::string query;
    MatchMode match_mode_;
    // Compiled pattern, valid only when match_mode_ == MatchMode::Regex. Built in
    // the constructor; an invalid pattern throws std::regex_error, which main()
    // turns into exit code 2.
    std::regex regex_;

    // True when options.newer_than_enabled is set. The cutoff is stored as whole
    // seconds on the file clock: a nanosecond file_time_type cannot represent
    // dates past ~2262 (int64 nanoseconds overflow), and a year-2999 cutoff is a
    // reasonable thing to ask for. Comparing in seconds sidesteps that.
    bool has_cutoff_ = false;
    std::int64_t cutoff_seconds_ = 0;
    // The --older-than bound, on the same clock: a file is reported only when
    // its mtime is strictly before it.
    bool has_upper_cutoff_ = false;
    std::int64_t upper_cutoff_seconds_ = 0;

    fs::path rootPath;
    std::vector<std::string> matches;
    // Parallel to `matches` whenever it matters (name mode with a --sort that
    // needs attributes); the content branch pushes a zeroed entry per file so
    // the two never drift apart in size.
    std::vector<MatchMeta> match_meta_;
    std::vector<ContentMatch> content_matches_;
    // options.content, lower-cased once when ignore_case is on.
    std::string content_needle_;
    mutable std::mutex results_mutex;

    std::atomic<std::uint64_t> filesScanned{0};
    std::atomic<std::uint64_t> directoriesScanned{0};
    std::atomic<std::uint64_t> skippedPaths{0};
    std::atomic<double> elapsedSeconds{0.0};

    // Set when --max-results has collected enough matches. Every worker checks
    // it between entries and drops its remaining work, so a limited scan over a
    // huge tree stops early instead of walking the whole thing.
    std::atomic<bool> stopRequested{false};

    std::mutex error_mutex;
    std::exception_ptr firstError;

    std::mutex visited_mutex;
    std::unordered_set<std::string> visited_directories;

    ThreadPool pool;
};

}  // namespace hyperfinder

#endif  // HYPERFINDER_FILE_SEARCHER_H
