# Architecture

A map of how hyperfinder is put together, for anyone changing it - and for
anyone deciding whether they want to build on `hyperfinder::core` directly.
Everything below describes the code as it is, not as it is planned to be.

## The shape of a run

```mermaid
flowchart LR
    A[main<br/>UTF-8 argv on Windows] --> B[parseArguments<br/>CLI11]
    B --> C[Options<br/>plain aggregate]
    C --> D[FileSearcher<br/>compiles regex, folds query,<br/>resolves the time cutoff]
    D --> E[submit root<br/>to the ThreadPool]
    E --> F[scanDirectory tasks]
    F --> G[enumerateInto<br/>FindFirstFileExW / directory_iterator]
    G --> H[considerEntry<br/>prune, descend, filter]
    H -->|name mode| I[found buffer<br/>merged under results_mutex]
    H -->|content mode| J[scanContent<br/>chunked byte-wise read]
    I --> K[sort once<br/>pool idle]
    J --> K
    K --> L[output layer<br/>lines / JSON / print0, colour, summary]
```

One run is: parse the command line into `Options`, hand them to a
`FileSearcher`, run `search()`, then let the output layer print what came back.
The library never writes to a stream and the executable never walks a tree -
the split is what keeps the search testable without capturing stdout.

## The pieces

| Piece | File | Job |
|---|---|---|
| CLI parsing | `src/cli.cpp` | CLI11 definition, positional resolution, size/date parsing, usage errors |
| Search core | `src/file_searcher.cpp` | the whole walk: enumerating, filtering, collecting, content scanning |
| Matchers | `src/match.cpp` | substring, glob, regex on names; extension rules; ASCII case folding |
| Ignore rules | `src/ignore.cpp` | gitignore parsing, precedence across nested files, and a linear-time matcher with git's wildmatch semantics |
| Terminal text | `src/terminal_text.cpp` | neutralises control characters before names and lines reach a TTY |
| Output | `src/output.cpp`, `src/json.cpp` | lines / NDJSON / print0, colour decisions, summary |
| Worker pool | `src/thread_pool.cpp` | fixed-size pool; `waitIdle()` returns when no task is queued or running |
| Options type | `include/hyperfinder/options.h` | the only contract between CLI and core: a plain aggregate |

## Threading model

The pool is fixed at `-j` threads (default: one per hardware core). The root is
submitted as one task; every directory task submits its subdirectories as new
tasks and merges its matches under `results_mutex` once per directory, not once
per match. `pool.waitIdle()` returns only when the queue is empty and no worker
is running, which is what makes the single sort afterwards safe.

Two consequences worth knowing before changing things:

- Discovery order is unpredictable, so the raw result order changes run to
  run. The one sort in `search()` is what the "deterministic output" promise
  rests on; anything that prints before the sort breaks it. `--sort size` and
  `--sort mtime` replace that lexicographic pass with a total order on the
  attribute, ties resolved by path: size and mtime ride along with every
  match, observed by the enumerator on Windows, written back by the filters
  when they stat, and covered by one match-only stat everywhere else.
- `--max-results` is cooperative: workers check `stopRequested` between
  entries, the merge raises the flag once enough matches are recorded, and
  directories already in flight finish but stop spawning work. The merge
  sorts and then truncates to exactly the limit in both modes; in content
  mode the unit is a file, so a file's lines always arrive together or not at
  all. With
  `--sort size` or `--sort mtime` the cooperative stop never fires, because a
  global order needs every match; the limit then truncates after the sort and
  means top-N.

## Platform handling

There are exactly two enumerators and everything else is shared:

- **Windows** - `FindFirstFileExW` in one call per entry returns the attributes,
  size and timestamp, so the filters usually need no second syscall. The wide
  name is converted to UTF-8 once. Junctions are reported as reparse points and
  not looked through unless `--follow-symlinks`; with it, every directory is
  canonicalised through `GetFinalPathNameByHandleW`, which resolves junctions
  too - `weakly_canonical` alone does not, and that gap once caused an endless
  scan (see the comment on `canonicalKey`).
- **Everywhere else** - `std::filesystem::directory_iterator` with
  `skip_permission_denied` and `error_code` overloads throughout.

UTF-8 is the project's internal encoding end to end: Windows argv arrives as
UTF-16 and is converted in `main`, paths are converted at the boundaries, and
content matching compares bytes with ASCII-only case folding so a multi-byte
sequence is never split or mangled. The cost of that choice is spelled out in
the comments of `match.h` - the gain is that a Persian or emoji file name
survives every platform the tests cover.

## Filters and their cost

`--gitignore` rides on the task, not on shared state: every directory task
carries an immutable `IgnoreChain` (a `shared_ptr` linked list of parsed
ignore files). A task that finds a `.gitignore` pushes one level on top and
hands the longer chain to its subdirectories; siblings share the rest. No
lock is taken and nothing is re-parsed. The levels above the search root are
built once in `search()` from the repository root down, each with a
`virtual_prefix` so its anchored patterns still see repository-relative
paths although entries are spelled relative to the search root.

`--ext`, `--exclude`, `--type` and the matchers work on names only. `--type`
changes which kinds are reported - a matching directory is still descended
into, and a link is reported under its own name without being looked through -
while size, time and content filters stay file-only. `--min-size`,
`--max-size`, `--newer-than` and `--older-than` need metadata; they take a stat call only when
active and only when the enumerator did not already supply the value, so an
unfiltered scan pays nothing for them. `--content` reads regular files in
64 KiB chunks, probes the first 8 KiB for a NUL (binary files are skipped
without a read of the rest), and skips files above `--content-max-size`.
`--quiet` folds into `--max-results 1`: the exit code is the whole answer, so
the walk stops spending work at the first match. `--exec` hands the results to
a runner that spawns one process per match, sequentially and in order.
posix_spawnp and CreateProcessW take the pieces as they are - no shell joins
them, so a file named "x; rm -rf ~" stays an argument - the program name is
looked up on PATH, and every failure is collected the way the searcher
collects its own: reported on stderr, counted, and turned into exit code 2 at
the end. `--exec-batch` is the same runner used once: a bare `{}` token fans
out into one argument per path, a token that only contains `{}` gets the
paths joined textually (for programs that parse the string), and a template
without the placeholder gets the whole list appended.

## Errors and exit codes

Failures are collected, not thrown across threads. Tasks catch, store the
first exception, and `search()` rethrows it once the pool is idle; unreadable
entries are counted in `paths_skipped` and reported on stderr instead of
stopping the scan. The executable maps this to the contract users script
against: `0` at least one match, `1` ran and found nothing, `2` could not run.
