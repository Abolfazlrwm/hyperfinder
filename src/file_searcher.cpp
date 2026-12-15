#include <hyperfinder/file_searcher.h>

#include <hyperfinder/match.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <fstream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

namespace fs = std::filesystem;

#if defined(_WIN32)
std::string wideToUtf8(const wchar_t* text, std::size_t length) {
    if (length == 0) return {};
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0,
                                             nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), out.data(), needed, nullptr,
                          nullptr);
    return out;
}
#endif

// --type picks which entry kinds are reported. No --type keeps the historic
// default, regular files only, so nothing changes for existing invocations.
bool wantsType(const std::string& types, char kind) {
    return types.empty() ? kind == 'f' : types.find(kind) != std::string::npos;
}

// A key that is identical for two paths that name the same directory.
//
// std::filesystem is not enough on Windows: libstdc++'s weakly_canonical only
// resolves symbolic links, and a junction is invisible to it, so a junction
// pointing back at an ancestor produced a fresh key at every level and the scan
// recursed until MAX_PATH. Opening the directory and asking Win32 for its final
// path resolves junctions too.
std::string canonicalKey(const fs::path& directory) {
#if defined(_WIN32)
    const HANDLE handle =
        ::CreateFileW(directory.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        std::wstring buffer(32768, L'\0');
        const DWORD length =
            ::GetFinalPathNameByHandleW(handle, buffer.data(), static_cast<DWORD>(buffer.size()),
                                        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        ::CloseHandle(handle);
        if (length > 0 && length < buffer.size()) {
            // NTFS compares names case-insensitively, so fold before comparing.
            return hyperfinder::toLowerAscii(wideToUtf8(buffer.data(), length));
        }
    }
#endif
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(directory, ec);
    return (ec ? directory : canonical).u8string();
}

#if defined(_WIN32)
// FILETIME counts 100 ns ticks from 1601-01-01, while file_time_type uses an
// epoch the standard library chooses. Sampling both clocks once gives the
// offset between them, which is preferable to hard-coding a constant that would
// be wrong on another implementation.
std::int64_t fileClockOffset100ns() {
    static const std::int64_t offset = [] {
        FILETIME now_filetime;
        // The precise variant is Windows 8+, and using it only when the target
        // version declares it keeps this compiling against older SDKs. The
        // fallback is accurate to ~16 ms, which is far below the one-second
        // granularity the comparison uses.
#if defined(_WIN32_WINNT) && (_WIN32_WINNT >= 0x0602)
        ::GetSystemTimePreciseAsFileTime(&now_filetime);
#else
        ::GetSystemTimeAsFileTime(&now_filetime);
#endif
        const std::int64_t now_ticks =
            (static_cast<std::int64_t>(now_filetime.dwHighDateTime) << 32) |
            static_cast<std::int64_t>(now_filetime.dwLowDateTime);
        using hundred_ns = std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>;
        const std::int64_t file_ticks = std::chrono::duration_cast<hundred_ns>(
                                            fs::file_time_type::clock::now().time_since_epoch())
                                            .count();
        // The epochs differ by whole seconds. Do not shift an exact midnight
        // by the time between the two clock reads.
        const auto seconds =
            std::chrono::round<std::chrono::seconds>(hundred_ns{file_ticks - now_ticks});
        return std::chrono::duration_cast<hundred_ns>(seconds).count();
    }();
    return offset;
}

// Converts the timestamp FindFirstFileExW already returned into the same whole
// seconds the rest of the scan compares against, so --newer-than does not need
// a second call per file.
std::int64_t filetimeToFileSeconds(const FILETIME& value) {
    const std::int64_t ticks = (static_cast<std::int64_t>(value.dwHighDateTime) << 32) |
                               static_cast<std::int64_t>(value.dwLowDateTime);
    const std::int64_t adjusted = ticks + fileClockOffset100ns();
    // Floor, not truncation: a pre-epoch timestamp must round down.
    std::int64_t seconds = adjusted / 10000000;
    if (adjusted % 10000000 < 0) --seconds;
    return seconds;
}
#endif

// --- Time helpers for --newer-than -----------------------------------------
//
// C++17 has no std::chrono::clock_cast, so a system_clock instant cannot be
// converted to a file_clock instant directly. Both clocks are wall clocks that
// advance at the same rate, so sampling their current offset once and applying
// it is enough for a date filter.
//
// Everything is done in whole seconds on purpose. std::filesystem::file_time_type
// is nanosecond-based on libstdc++, and int64 nanoseconds overflow in 2262, so a
// cutoff like 2999-01-01 cannot be represented as a file_time_type at all
// (system_clock::from_time_t would overflow while scaling seconds to
// nanoseconds). Seconds are plenty for a one-day-granularity filter.

// Offset between the file clock and the system clock, in whole seconds.
std::int64_t fileClockOffsetSeconds() {
    // Round the difference, not the readings. With a future file-clock epoch
    // (libstdc++) truncating each reading adds a second to the midnight cutoff.
    // Microseconds also keep distant epochs within the signed duration range.
    using std::chrono::duration_cast;
    using std::chrono::microseconds;
    const auto sys =
        duration_cast<microseconds>(std::chrono::system_clock::now().time_since_epoch());
    const auto file =
        duration_cast<microseconds>(fs::file_time_type::clock::now().time_since_epoch());
    return std::chrono::round<std::chrono::seconds>(file - sys).count();
}

// Converts a system-clock time_t (seconds since the Unix epoch) to seconds on
// the file clock.
std::int64_t systemSecondsToFileSeconds(std::time_t system_seconds) {
    return static_cast<std::int64_t>(system_seconds) + fileClockOffsetSeconds();
}

bool isLeapYear(int year) {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int daysInMonth(int year, int month) {
    static const int lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && isLeapYear(year)) return 29;
    return lengths[month - 1];
}

// Parses "YYYY-MM-DD" as local midnight and returns it in whole seconds on the
// file clock. Returns false when the text is not a valid date; the day is
// checked against the real length of the month, so "2026-02-31" is rejected
// rather than silently rolled into March.
bool parseIsoDate(std::string_view text, std::int64_t& out_seconds) {
    if (text.size() != 10 || text[4] != '-' || text[7] != '-') return false;

    const auto digits = [](std::string_view s, std::size_t offset, std::size_t count, int& value) {
        value = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const char c = s[offset + i];
            if (c < '0' || c > '9') return false;
            value = value * 10 + (c - '0');
        }
        return true;
    };

    int year = 0;
    int month = 0;
    int day = 0;
    if (!digits(text, 0, 4, year) || !digits(text, 5, 2, month) || !digits(text, 8, 2, day)) {
        return false;
    }
    if (month < 1 || month > 12) return false;
    if (day < 1 || day > daysInMonth(year, month)) return false;

    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_isdst = -1;  // let mktime decide whether DST applies to that date
    const std::time_t local = std::mktime(&tm);
    if (local == static_cast<std::time_t>(-1)) return false;

    out_seconds = systemSecondsToFileSeconds(local);
    return true;
}

// --- Content search helpers -------------------------------------------------

// Streaming read size. A match that straddles two chunks is still found because
// the current line is accumulated across chunk boundaries before it is tested.
constexpr std::size_t kContentChunk = 64 * 1024;
// A file whose first bytes contain a NUL is treated as binary and skipped.
constexpr std::size_t kBinaryProbe = 8 * 1024;
// Long lines are cut to this many bytes before they are printed.
constexpr std::size_t kMaxLineLength = 200;

// ASCII-only case-insensitive find. `needle_lower` must already be lower-cased;
// bytes >= 0x80 are compared unchanged, so UTF-8 sequences match exactly.
std::size_t findAsciiCaseInsensitive(std::string_view haystack, std::string_view needle_lower) {
    if (needle_lower.empty()) return 0;
    if (needle_lower.size() > haystack.size()) return std::string_view::npos;
    const std::size_t n = needle_lower.size();
    for (std::size_t i = 0; i + n <= haystack.size(); ++i) {
        std::size_t j = 0;
        for (; j < n; ++j) {
            char c = haystack[i + j];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c != needle_lower[j]) break;
        }
        if (j == n) return i;
    }
    return std::string_view::npos;
}

// Truncates `line` to `max` bytes without splitting a UTF-8 code point, and
// marks the cut with an ellipsis.
std::string truncateLine(std::string_view line, std::size_t max) {
    if (line.size() <= max) return std::string(line);
    std::size_t cut = max;
    // Back off while the byte at the cut is a continuation byte (10xxxxxx), so
    // the ellipsis never lands inside a multi-byte sequence.
    while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80)
        --cut;
    std::string out(line.substr(0, cut));
    out += "...";
    return out;
}

// --- .gitignore helpers -------------------------------------------------------

// Git folds case in ignore rules where the file system does (core.ignorecase
// defaults to true on Windows and on macOS's case-insensitive volumes).
#if defined(_WIN32) || defined(__APPLE__)
constexpr bool kIgnoreCaseInsensitive = true;
#else
constexpr bool kIgnoreCaseInsensitive = false;
#endif

// An ignore file is a few hundred bytes; a multi-megabyte one is not a real
// .gitignore and is not worth reading on every directory that has it.
constexpr std::uintmax_t kMaxIgnoreFileSize = 1024 * 1024;

// Reads an ignore file into `out`. Missing, unreadable or oversized files are
// simply not rule sources, exactly as git skips an unreadable .gitignore.
bool readIgnoreFile(const fs::path& file, std::string& out) {
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || ec) return false;
    const std::uintmax_t size = fs::file_size(file, ec);
    if (ec || size > kMaxIgnoreFileSize) return false;
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    out.assign(static_cast<std::size_t>(size), '\0');
    in.read(out.data(), static_cast<std::streamsize>(size));
    out.resize(static_cast<std::size_t>(in.gcount()));
    return true;
}

// `directory` spelled as the prefix of its entries' paths: the enumerators
// build a child as directory + separator + name, unless the directory already
// ends in a separator (a drive root, "/").
std::string entryPrefix(const fs::path& directory) {
    std::string prefix = directory.u8string();
    const bool ends_in_separator =
        !prefix.empty() &&
        (prefix.back() == '/' || (fs::path::preferred_separator == '\\' && prefix.back() == '\\'));
    if (!ends_in_separator) prefix.push_back(static_cast<char>(fs::path::preferred_separator));
    return prefix;
}

}  // namespace

namespace hyperfinder {

#if defined(_WIN32)
bool isLinkReparseTag(std::uint32_t tag) noexcept {
    // Bit 29 of a reparse tag is Microsoft's "name surrogate" flag: the entry
    // stands in for another named entity. IsReparseTagNameSurrogate tests the
    // same bit; spelled out so the rule is visible where it is applied.
    return (tag & 0x20000000u) != 0;
}
#endif

FileSearcher::FileSearcher(Options opts)
    : options(std::move(opts)),
      query(options.ignore_case ? toLowerAscii(options.query) : options.query),
      match_mode_(options.match_mode),
      // std::regex with ECMAScript grammar and, when case-insensitive, the icase
      // flag (which folds ASCII only, matching the project's case rule). A bad
      // pattern throws std::regex_error here; the caller reports it as a usage
      // error with exit code 2.
      regex_(match_mode_ == MatchMode::Regex
                 ? std::regex(options.query, options.ignore_case
                                                 ? std::regex::ECMAScript | std::regex::icase
                                                 : std::regex::ECMAScript)
                 : std::regex()),
      rootPath(fs::u8path(options.root)),
      content_needle_(options.ignore_case ? toLowerAscii(options.content) : options.content),
      pool(options.threads == 0 ? ThreadPool::defaultThreadCount() : options.threads) {
    // Resolve the --newer-than cutoff once, before any worker starts. A relative
    // window is measured back from "now" on the file clock; an ISO date is local
    // midnight of that day, converted from the system clock. The CLI validates
    // the date, so a bad value here means the two layers disagree; throw rather
    // than silently matching everything.
    const std::int64_t now_seconds = std::chrono::floor<std::chrono::seconds>(
                                         fs::file_time_type::clock::now().time_since_epoch())
                                         .count();
    if (options.newer_than_enabled) {
        if (!options.newer_than_date.empty()) {
            if (!parseIsoDate(options.newer_than_date, cutoff_seconds_)) {
                throw std::invalid_argument("invalid --newer-than date: " +
                                            options.newer_than_date);
            }
        } else {
            cutoff_seconds_ = now_seconds - options.newer_than.count();
        }
        has_cutoff_ = true;
    }
    // --older-than resolves the same way and bounds the other side.
    if (options.older_than_enabled) {
        if (!options.older_than_date.empty()) {
            if (!parseIsoDate(options.older_than_date, upper_cutoff_seconds_)) {
                throw std::invalid_argument("invalid --older-than date: " +
                                            options.older_than_date);
            }
        } else {
            upper_cutoff_seconds_ = now_seconds - options.older_than.count();
        }
        has_upper_cutoff_ = true;
    }
    // Both bounds resolved: a window that is empty by construction is a
    // mistake in the invocation, not a search that happens to find nothing.
    if (has_cutoff_ && has_upper_cutoff_ && upper_cutoff_seconds_ <= cutoff_seconds_) {
        throw std::invalid_argument(
            "--older-than and --newer-than leave no time window between them");
    }

    // --absolute: anchor the scan at the absolute form of the root once, so
    // every reported path comes out absolute without converting per result.
    // A root that cannot be resolved (a deleted working directory, say) keeps
    // the original form rather than failing the scan.
    if (options.absolute_path) {
        std::error_code absolute_ec;
        const fs::path resolved = fs::absolute(rootPath, absolute_ec);
        if (!absolute_ec) rootPath = resolved.lexically_normal();
    }

    // Normalise the separator style once, at the root. std::filesystem appends
    // the native separator to whatever form the parent path already has, so a
    // root written as "C:/data" produced results like "C:/data\sub\file.txt".
    rootPath.make_preferred();
}

FileSearcher::FileSearcher(const std::string& q, const fs::path& root)
    : FileSearcher([&q, &root] {
          Options opts;
          opts.query = q;
          opts.root = root.u8string();
          return opts;
      }()) {
}

bool FileSearcher::nameMatches(std::string_view filename) const {
    switch (match_mode_) {
        case MatchMode::Substring:
            // Folding in place instead of building a lower-cased copy of the
            // name: the copy was one heap allocation per file, which is the
            // single most frequent allocation in a scan. `query` is already
            // folded once in the constructor.
            return options.ignore_case
                     ? findAsciiCaseInsensitive(filename, query) != std::string::npos
                     : filename.find(query) != std::string::npos;

        case MatchMode::Glob: {
            // Fold both sides when case-insensitive; globMatch is byte-wise, so the
            // ASCII-only fold keeps multi-byte names intact.
            const std::string needle =
                options.ignore_case ? toLowerAscii(options.query) : options.query;
            // One side of the ternary is a string and the other a view, so the
            // result has to be named explicitly.
            const std::string haystack =
                options.ignore_case ? toLowerAscii(filename) : std::string(filename);
            return globMatch(needle, haystack);
        }

        case MatchMode::Regex:
            // regex_search, not full match: a query like "log" matches "build.log".
            // The iterator overload is the only one that accepts a string_view,
            // and it does not copy the name.
            return std::regex_search(filename.begin(), filename.end(), regex_);
    }
    return false;  // unreachable
}

bool FileSearcher::passesSizeAndTime(EntryRecord& entry) {
    // A stat is only taken for a filter that is actually in use, and never
    // when the enumerator already returned the value. Whatever a filter
    // observes is written back into the record, so --sort never repeats the
    // call for the same file.
    const bool size_filter =
        options.min_size > 0 || options.max_size != std::numeric_limits<std::uintmax_t>::max();
    if (size_filter) {
        std::uintmax_t size = entry.size;
        if (!entry.size_known) {
            std::error_code ec;
            size = fs::file_size(fs::u8path(entry.full), ec);
            if (ec) {
                skippedPaths.fetch_add(1);
                return false;
            }
            entry.size = size;
            entry.size_known = true;
        }
        if (size < options.min_size || size > options.max_size) return false;
    }

    if (has_cutoff_ || has_upper_cutoff_) {
        std::int64_t mtime_seconds = entry.mtime_seconds;
        if (!entry.mtime_known) {
            std::error_code ec;
            const fs::file_time_type mtime = fs::last_write_time(fs::u8path(entry.full), ec);
            if (ec) {
                skippedPaths.fetch_add(1);
                return false;
            }
            mtime_seconds =
                std::chrono::floor<std::chrono::seconds>(mtime.time_since_epoch()).count();
            entry.mtime_seconds = mtime_seconds;
            entry.mtime_known = true;
        }
        // "Newer than X" includes X itself, so a file touched exactly at the
        // cutoff is reported; "older than X" excludes it, so the two flags
        // given the same X split the files without overlap or gap.
        if (has_cutoff_ && mtime_seconds < cutoff_seconds_) return false;
        if (has_upper_cutoff_ && mtime_seconds >= upper_cutoff_seconds_) return false;
    }

    return true;
}

void FileSearcher::submitContent(const fs::path& path) {
    // --max-results: once satisfied, no new content scans start.
    if (stopRequested.load(std::memory_order_relaxed)) return;
    pool.enqueue([this, path] {
        try {
            scanContent(path);
        } catch (...) {
            recordError(std::current_exception());
        }
    });
}

void FileSearcher::scanContent(const fs::path& path) {
    if (stopRequested.load(std::memory_order_relaxed)) return;

    // Size guard: a file bigger than the limit is skipped rather than read.
    std::error_code size_ec;
    const std::uintmax_t size = fs::file_size(path, size_ec);
    if (size_ec) {
        skippedPaths.fetch_add(1);
        return;
    }
    if (size > options.content_max_size) return;

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        skippedPaths.fetch_add(1);
        return;
    }

    std::vector<ContentMatch> local;
    std::string line;
    line.reserve(256);
    std::size_t line_number = 1;
    bool binary = false;
    bool first_chunk = true;

    const auto process_line = [&]() {
        std::string_view view(line);
        // CRLF: the CR belongs to the line terminator, not the text.
        if (!view.empty() && view.back() == '\r') view.remove_suffix(1);

        const bool hit = options.ignore_case ? findAsciiCaseInsensitive(view, content_needle_) !=
                                                   std::string_view::npos
                                             : view.find(options.content) != std::string_view::npos;
        if (hit) {
            ContentMatch match;
            match.path = path.u8string();
            match.line = line_number;
            match.text = truncateLine(view, kMaxLineLength);
            local.push_back(std::move(match));
        }
        line.clear();
    };

    // Feeds a chunk into the current-line buffer. The line is only tested at a
    // '\n', so a match split across two chunks is still found: both halves are
    // appended to the same buffer before it is examined.
    const auto consume = [&](const char* data, std::size_t count) {
        if (first_chunk) {
            first_chunk = false;
            const std::size_t probe = count < kBinaryProbe ? count : kBinaryProbe;
            if (std::memchr(data, '\0', probe) != nullptr) {
                binary = true;
                return;
            }
        }
        const char* p = data;
        const char* const end = data + count;
        while (p < end) {
            const auto* nl =
                static_cast<const char*>(std::memchr(p, '\n', static_cast<std::size_t>(end - p)));
            if (nl == nullptr) {
                line.append(p, static_cast<std::size_t>(end - p));
                break;
            }
            line.append(p, static_cast<std::size_t>(nl - p));
            process_line();
            ++line_number;
            p = nl + 1;
        }
    };

    std::vector<char> buffer(kContentChunk);
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        consume(buffer.data(), static_cast<std::size_t>(got));
        if (binary) break;
    }
    if (binary) return;

    // A file that does not end in a newline still has a final line.
    if (!line.empty()) process_line();

    if (!local.empty()) {
        std::lock_guard<std::mutex> lock(results_mutex);
        matches.push_back(path.u8string());
        match_meta_.push_back(MatchMeta{size, 0});
        content_matches_.insert(content_matches_.end(), std::make_move_iterator(local.begin()),
                                std::make_move_iterator(local.end()));
        // In content mode the limit counts matching files, and the stop flag
        // goes up when enough of them have been read. A sort by attributes
        // needs the whole walk, so the limit waits for it instead.
        if (options.max_results > 0 && options.sort_mode == SortMode::Path &&
            matches.size() >= options.max_results)
            stopRequested.store(true, std::memory_order_relaxed);
    }
}

void FileSearcher::scanDirectory(const fs::path& path, std::size_t depth,
                                 const IgnoreChain& inherited) {
    // A queued task that arrived after --max-results was satisfied has nothing
    // left to do.
    if (stopRequested.load(std::memory_order_relaxed)) return;

    // The directory's own .gitignore governs its entries and everything below.
    const IgnoreChain ignores =
        options.respect_gitignore ? withIgnoreFile(path, inherited) : inherited;

    // Matches found by this task, merged under one lock when the directory is
    // finished, so a directory with many hits takes the results mutex once
    // instead of once per match.
    std::vector<std::pair<std::string, MatchMeta>> found;
    enumerateInto(path, depth, ignores, found);

    if (!found.empty()) {
        std::lock_guard<std::mutex> lock(results_mutex);
        for (std::pair<std::string, MatchMeta>& hit : found) {
            matches.push_back(std::move(hit.first));
            match_meta_.push_back(hit.second);
        }
        // Once the limit is reached, ask every worker to stop; the tasks still
        // queued drain without doing work. A sort by size or mtime needs every
        // match, so its limit applies to the sorted list afterwards instead.
        if (options.max_results > 0 && options.sort_mode == SortMode::Path &&
            matches.size() >= options.max_results)
            stopRequested.store(true, std::memory_order_relaxed);
    }
}

// Applies the search rules to one entry. Everything that decides whether an
// entry is reported, descended into or ignored lives here, so the Windows and
// the POSIX enumerator cannot drift apart.
void FileSearcher::considerEntry(EntryRecord& entry, std::size_t depth, const IgnoreChain& ignores,
                                 std::vector<std::pair<std::string, MatchMeta>>& found) {
    // Hidden and excluded entries are pruned before anything else: not counted,
    // not reported, and a directory among them is never enqueued as a task.
    if ((!options.include_hidden && entry.hidden) || matchesAnyGlob(entry.name, options.exclude)) {
        return;
    }

    // --gitignore prunes the same way. The repository's own .git (a directory,
    // or a file in a worktree or submodule) is never part of the results, even
    // with --hidden, which is what git itself does. A link is judged as a
    // non-directory: git does not look through links either.
    if (options.respect_gitignore &&
        (entry.name == ".git" || isIgnored(ignores.get(), entry.full, entry.name, entry.directory)))
        return;

    bool is_directory = entry.directory;
    bool is_regular = entry.regular_file;

    if (entry.link) {
        // --type l reports the link itself, under its own name, whether or not
        // the target is looked through. Without it a link stays invisible
        // unless --follow-symlinks resolves it - that guarantee is what keeps
        // a bare scan from ever touching a link target.
        if (wantsType(options.types, 'l')) {
            const bool link_name_ok = options.query.empty() || nameMatches(entry.name);
            if (link_name_ok && matchesExtension(entry.name, options.extensions))
                found.emplace_back(entry.full, MatchMeta{entry.size, entry.mtime_seconds});
        }
        if (!options.follow_symlinks) return;
        std::error_code target_ec;
        const fs::file_status target = fs::status(fs::u8path(entry.full), target_ec);
        if (target_ec) {
            skippedPaths.fetch_add(1);
            return;
        }
        is_directory = fs::is_directory(target);
        is_regular = fs::is_regular_file(target);
    }

    if (is_directory) {
        // A directory is reported under its own name when --type asks for it;
        // the descent below happens regardless of whether the name matched.
        if (wantsType(options.types, 'd')) {
            const bool dir_name_ok = options.query.empty() || nameMatches(entry.name);
            if (dir_name_ok)
                found.emplace_back(entry.full, MatchMeta{entry.size, entry.mtime_seconds});
        }
        // `depth` is the level of this directory, so its children sit at
        // depth + 1 and may only be descended into while depth < max_depth.
        if (depth >= options.max_depth) return;
        const fs::path child = fs::u8path(entry.full);
        // With --follow-symlinks every directory reached is recorded, so a link
        // or junction pointing back at an ancestor is caught before it can be
        // scanned twice.
        if (options.follow_symlinks && markVisited(child)) return;
        submit(child, depth + 1, ignores);
        return;
    }

    if (!is_regular) return;

    filesScanned.fetch_add(1);
    // The kind gate comes before the name filters: with --type d, regular
    // files are neither reported nor content-scanned, but they are still
    // counted as scanned so the summary keeps its meaning.
    if (!wantsType(options.types, 'f')) return;
    // An empty query means "any name": --content is usually run without a name
    // filter.
    const bool name_ok = options.query.empty() || nameMatches(entry.name);
    if (!matchesExtension(entry.name, options.extensions) || !name_ok) return;
    if (!passesSizeAndTime(entry)) return;

    if (options.content.empty()) {
        // --sort needs both attributes: the enumerator supplies them on
        // Windows, the filters write back whatever they stat, and anything
        // still missing costs one stat per MATCH here - never per scanned
        // file. A stat that fails (a file removed mid-scan) leaves the zero,
        // which sorts to the end; the path is still reported.
        if (options.sort_mode != SortMode::Path) {
            if (!entry.size_known) {
                std::error_code size_ec;
                const std::uintmax_t observed = fs::file_size(fs::u8path(entry.full), size_ec);
                if (!size_ec) {
                    entry.size = observed;
                    entry.size_known = true;
                }
            }
            if (!entry.mtime_known) {
                std::error_code time_ec;
                const fs::file_time_type observed =
                    fs::last_write_time(fs::u8path(entry.full), time_ec);
                if (!time_ec) {
                    entry.mtime_seconds =
                        std::chrono::floor<std::chrono::seconds>(observed.time_since_epoch())
                            .count();
                    entry.mtime_known = true;
                }
            }
        }
        found.emplace_back(entry.full, MatchMeta{entry.size, entry.mtime_seconds});
    } else {
        submitContent(fs::u8path(entry.full));
    }
}

#if defined(_WIN32)
void FileSearcher::enumerateInto(const fs::path& path, std::size_t depth,
                                 const IgnoreChain& ignores,
                                 std::vector<std::pair<std::string, MatchMeta>>& found) {
    // FindFirstFileExW returns the attributes, the size and the timestamp
    // together with the name, so an entry costs one call into the kernel
    // instead of a listing plus a GetFileAttributesW. FindExInfoBasic omits the
    // 8.3 short name and FIND_FIRST_EX_LARGE_FETCH asks for a larger buffer, so
    // a directory with many entries needs fewer round trips.
    std::wstring pattern = path.wstring();
    if (pattern.empty() || pattern.back() != L'\\') pattern.push_back(L'\\');
    pattern.push_back(L'*');

    WIN32_FIND_DATAW data;
    const HANDLE handle =
        ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                           FIND_FIRST_EX_LARGE_FETCH);
    if (handle == INVALID_HANDLE_VALUE) {
        // An empty directory is not a failure: the provider reports "no files"
        // for it. Anything else - a path past MAX_PATH, a directory removed
        // mid-scan - is counted as skipped, which is how it was reported before.
        const DWORD error = ::GetLastError();
        const DWORD attributes = ::GetFileAttributesW(path.c_str());
        if (error == ERROR_FILE_NOT_FOUND && attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            directoriesScanned.fetch_add(1);
        } else {
            skippedPaths.fetch_add(1);
        }
        return;
    }

    directoriesScanned.fetch_add(1);

    // The directory part is converted once, not once per entry.
    std::string prefix = path.u8string();
    if (!prefix.empty() && prefix.back() != '\\') prefix.push_back('\\');

    std::string name;
    std::string full;
    bool stopped_early = false;
    do {
        const wchar_t* wide_name = data.cFileName;
        // FindFirstFileExW lists "." and ".."; directory_iterator does not.
        if (wide_name[0] == L'.' &&
            (wide_name[1] == L'\0' || (wide_name[1] == L'.' && wide_name[2] == L'\0'))) {
            continue;
        }

        name = wideToUtf8(wide_name, std::wcslen(wide_name));
        full.assign(prefix);
        full += name;

        // Same between-entry check as the POSIX enumerator.
        if (stopRequested.load(std::memory_order_relaxed)) {
            stopped_early = true;
            break;
        }

        EntryRecord record;
        record.name = name;
        record.full = full;
        record.hidden =
            (data.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0 || isHiddenByName(name);
        // Only name-surrogate reparse points (symbolic links, junctions, WSL
        // links) redirect to another entry. App execution aliases, dedup and
        // cloud placeholders and WOF-compressed files are reparse points too,
        // but they ARE the file: classifying them as links hid every alias in
        // WindowsApps (python.exe, winget.exe, ...) from a plain search.
        record.link = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                      isLinkReparseTag(data.dwReserved0);
        record.directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        record.regular_file = !record.directory && !record.link;
        record.size_known = true;
        record.mtime_known = true;
        record.size = (static_cast<std::uintmax_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        record.mtime_seconds = filetimeToFileSeconds(data.ftLastWriteTime);

        considerEntry(record, depth, ignores, found);
    } while (::FindNextFileW(handle, &data));

    // A listing that stops early loses entries silently, so a real failure is
    // counted rather than ignored. GetLastError is only meaningful when
    // FindNextFileW itself ended the loop: after a deliberate --max-results
    // stop it holds whatever the last unrelated call left there, which used
    // to surface as a bogus "could not be read" warning.
    if (!stopped_early && ::GetLastError() != ERROR_NO_MORE_FILES) skippedPaths.fetch_add(1);

    ::FindClose(handle);
}
#else
void FileSearcher::enumerateInto(const fs::path& path, std::size_t depth,
                                 const IgnoreChain& ignores,
                                 std::vector<std::pair<std::string, MatchMeta>>& found) {
    // skip_permission_denied asks the iterator to walk past entries it is not
    // allowed to read instead of throwing. All remaining filesystem calls use
    // the error_code overloads, so nothing escapes as an exception.
    std::error_code ec;
    fs::directory_iterator it(path, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        skippedPaths.fetch_add(1);
        return;
    }

    directoriesScanned.fetch_add(1);

    const fs::directory_iterator end;
    while (it != end) {
        // Between entries, not only between directories: the point of the
        // limit is to stop spending work as soon as it is reached.
        if (stopRequested.load(std::memory_order_relaxed)) break;
        const fs::directory_entry& entry = *it;

        std::error_code entry_ec;
        const fs::file_status link_status = entry.symlink_status(entry_ec);
        if (entry_ec) {
            skippedPaths.fetch_add(1);
        } else {
            std::string name = entry.path().filename().u8string();
            std::string full = entry.path().u8string();

            EntryRecord record;
            record.name = name;
            record.full = full;
            record.hidden = isHiddenByName(name);
            record.link = fs::is_symlink(link_status);
            // Taken from symlink_status, so a link is neither a directory nor a
            // regular file here: considerEntry decides whether to look through
            // it.
            record.directory = fs::is_directory(link_status);
            record.regular_file = fs::is_regular_file(link_status);

            considerEntry(record, depth, ignores, found);
        }

        it.increment(ec);
        if (ec) {
            skippedPaths.fetch_add(1);
            break;
        }
    }
}
#endif

void FileSearcher::submit(const fs::path& path, std::size_t depth, IgnoreChain ignores) {
    // --max-results: once satisfied, no new directory work starts.
    if (stopRequested.load(std::memory_order_relaxed)) return;
    pool.enqueue([this, path, depth, ignores = std::move(ignores)] {
        try {
            scanDirectory(path, depth, ignores);
        } catch (...) {
            // Without this the exception would land in a future nobody reads
            // and the subtree would silently disappear. Store the first one and
            // rethrow it from search() instead.
            recordError(std::current_exception());
        }
    });
}

void FileSearcher::recordError(std::exception_ptr error) {
    std::lock_guard<std::mutex> lock(error_mutex);
    if (!firstError) firstError = error;
}

IgnoreChain FileSearcher::withIgnoreFile(const fs::path& directory,
                                         const IgnoreChain& inherited) const {
    std::string text;
    if (!readIgnoreFile(directory / ".gitignore", text)) return inherited;
    IgnoreRules rules = IgnoreRules::parse(text, kIgnoreCaseInsensitive);
    if (rules.empty()) return inherited;
    auto level = std::make_shared<IgnoreLevel>();
    level->base = entryPrefix(directory);
    level->rules = std::move(rules);
    level->parent = inherited;
    return level;
}

IgnoreChain FileSearcher::ancestorIgnores() const {
    // Find the repository: the nearest directory at or above the search root
    // that holds a .git entry (a directory, or a file in a worktree).
    std::error_code ec;
    fs::path root_absolute = fs::absolute(rootPath, ec);
    if (ec) return {};
    root_absolute = root_absolute.lexically_normal();
    // lexically_normal keeps a trailing separator as an empty last element;
    // drop it so parent_path() walks upwards.
    if (!root_absolute.has_filename() && root_absolute.has_relative_path())
        root_absolute = root_absolute.parent_path();

    fs::path repository;
    for (fs::path probe = root_absolute;; probe = probe.parent_path()) {
        if (fs::exists(probe / ".git", ec)) {
            repository = probe;
            break;
        }
        if (probe == probe.parent_path() || probe.empty()) return {};
    }

    // The directories from the repository root down to the search root's
    // parent; the root's own .gitignore is read when the walk scans it.
    std::vector<fs::path> chain;
    for (fs::path step = root_absolute; step != repository; step = step.parent_path()) {
        chain.push_back(step.parent_path());
        if (step == step.parent_path()) return {};  // the root is not under the repository
    }

    // Entry paths are spelled relative to the search root as the user gave
    // it, so every ancestor level strips the root's own prefix and prepends
    // the path from the ancestor down to the root instead.
    const std::string root_prefix = entryPrefix(rootPath);
    const auto make_level = [&](const fs::path& directory, IgnoreRules rules,
                                const IgnoreChain& parent) {
        auto level = std::make_shared<IgnoreLevel>();
        level->base = root_prefix;
        const fs::path below = root_absolute.lexically_relative(directory);
        if (!below.empty() && below != ".") level->virtual_prefix = below.generic_u8string() + "/";
        level->rules = std::move(rules);
        level->parent = parent;
        return IgnoreChain(level);
    };

    IgnoreChain result;
    std::string text;
    // .git/info/exclude has the lowest precedence of all.
    if (readIgnoreFile(repository / ".git" / "info" / "exclude", text)) {
        IgnoreRules rules = IgnoreRules::parse(text, kIgnoreCaseInsensitive);
        if (!rules.empty()) result = make_level(repository, std::move(rules), result);
    }
    // Shallowest first, so a deeper file ends up nearer the head of the chain
    // and wins, as in git.
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        if (!readIgnoreFile(*it / ".gitignore", text)) continue;
        IgnoreRules rules = IgnoreRules::parse(text, kIgnoreCaseInsensitive);
        if (!rules.empty()) result = make_level(*it, std::move(rules), result);
    }
    return result;
}

bool FileSearcher::markVisited(const fs::path& directory) {
    const std::string key = canonicalKey(directory);
    std::lock_guard<std::mutex> lock(visited_mutex);
    return !visited_directories.insert(key).second;
}

void FileSearcher::search() {
    std::error_code root_ec;
    if (!fs::is_directory(rootPath, root_ec)) {
        throw std::runtime_error("cannot scan '" + rootPath.u8string() + "': not a directory");
    }

    {
        std::lock_guard<std::mutex> lock(results_mutex);
        matches.clear();
        match_meta_.clear();
        content_matches_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(visited_mutex);
        visited_directories.clear();
    }
    filesScanned.store(0);
    directoriesScanned.store(0);
    skippedPaths.store(0);
    // A previous search that hit --max-results left the flag up; without the
    // reset every later search() on this object would return nothing.
    stopRequested.store(false);
    {
        std::lock_guard<std::mutex> lock(error_mutex);
        firstError = nullptr;
    }

    const auto start = std::chrono::steady_clock::now();

    // The root is marked so that a link pointing back at it is not followed a
    // second time.
    if (options.follow_symlinks) markVisited(rootPath);

    submit(rootPath, 0, options.respect_gitignore ? ancestorIgnores() : IgnoreChain());
    // Every directory task spawns further tasks for its subdirectories, so the
    // pool is only idle once the whole tree has been visited.
    pool.waitIdle();

    if (firstError) std::rethrow_exception(firstError);

    if (options.sort_mode != SortMode::Path && options.content.empty()) {
        // A global order needs every match, so the walk could not stop early:
        // sort first, then truncate, which makes --max-results mean "the N
        // biggest / newest" instead of "the first N the walk happened to
        // find".
        sortMatchesByAttributes();
        if (options.max_results > 0 && matches.size() > options.max_results) {
            matches.resize(options.max_results);
            match_meta_.resize(options.max_results);
        }
    } else {
        // Worker threads finish in an unpredictable order, so the raw result
        // order changes from run to run. Sort once here; no task is running
        // any more.
        std::sort(matches.begin(), matches.end());
        std::sort(content_matches_.begin(), content_matches_.end(),
                  [](const ContentMatch& a, const ContentMatch& b) {
                      if (a.path != b.path) return a.path < b.path;
                      return a.line < b.line;
                  });

        // Directories and files already in flight when the limit hit may have
        // pushed a few matches past it. Keep the first `limit` in path order -
        // after the sort, so the survivors do not depend on which worker
        // happened to finish first. In content mode the limit counts files:
        // the lines of a dropped file go with it, and a kept file keeps all
        // of its lines, so no file is ever split in half.
        if (options.max_results > 0 && matches.size() > options.max_results) {
            matches.resize(options.max_results);
            match_meta_.clear();
            if (!options.content.empty()) {
                const std::string& last_kept = matches.back();
                content_matches_.erase(std::find_if(content_matches_.begin(),
                                                    content_matches_.end(),
                                                    [&last_kept](const ContentMatch& m) {
                                                        return m.path > last_kept;
                                                    }),
                                       content_matches_.end());
            }
        }
    }

    elapsedSeconds.store(
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
}

void FileSearcher::sortMatchesByAttributes() {
    const std::size_t count = matches.size();
    std::vector<std::size_t> order(count);
    std::iota(order.begin(), order.end(), 0);
    const SortMode mode = options.sort_mode;
    // A total order on purpose: the primary key decides when it differs, and
    // the path decides everything else. A stable sort would not help - the
    // worker order it would preserve is nondeterministic.
    std::sort(order.begin(), order.end(), [this, mode](std::size_t a, std::size_t b) {
        if (mode == SortMode::Size) {
            if (match_meta_[a].size != match_meta_[b].size)
                return match_meta_[a].size > match_meta_[b].size;
        } else {
            if (match_meta_[a].mtime_seconds != match_meta_[b].mtime_seconds)
                return match_meta_[a].mtime_seconds > match_meta_[b].mtime_seconds;
        }
        return matches[a] < matches[b];
    });

    std::vector<std::string> paths;
    std::vector<MatchMeta> metas;
    paths.reserve(count);
    metas.reserve(count);
    for (const std::size_t index : order) {
        paths.push_back(std::move(matches[index]));
        metas.push_back(match_meta_[index]);
    }
    matches.swap(paths);
    match_meta_.swap(metas);
}

const std::vector<std::string>& FileSearcher::results() const noexcept {
    return matches;
}

const std::vector<ContentMatch>& FileSearcher::contentMatches() const noexcept {
    return content_matches_;
}

SearchStats FileSearcher::stats() const {
    SearchStats result;
    result.files_scanned = filesScanned.load();
    result.directories_scanned = directoriesScanned.load();
    result.paths_skipped = skippedPaths.load();
    result.elapsed_seconds = elapsedSeconds.load();
    return result;
}

std::uint64_t FileSearcher::getScannedCount() const {
    return filesScanned.load();
}

std::uint64_t FileSearcher::getSkippedCount() const {
    return skippedPaths.load();
}

}  // namespace hyperfinder
