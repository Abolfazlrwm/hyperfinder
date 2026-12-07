# Changelog

Notable changes to hyperfinder, newest first. Within 1.x the command line and
the JSON shape are stable; breaking changes, if they ever happen, land in a
2.0 and are called out here. The CMake package uses SameMajorVersion, so a
consumer asking for 1.x never silently gets 2.x.

## [1.8.1] - 2026-12-07

### Security

- **`--gitignore`: a crafted pattern could stall the scan.** The gitignore
  matcher was a port of git's recursive `dowild()`, and a pattern with many
  `*` and a late mismatch drives that algorithm into exponential work: one
  45-byte pattern took 18 million recursive calls against a 127-byte path,
  more than ten seconds per entry under the sanitizers. Because patterns come
  from the `.gitignore` files of the repository being searched, a hostile
  repository could make `hyperfinder --gitignore` effectively hang. Found by
  the fuzz job added in 1.8.0, twice: once on its first run on `main`, and
  again (with a `/` in the path) against a first, narrower fix.

  Patterns are now compiled once, when the `.gitignore` is read, into tokens
  that are matched by sweeping the path once per token - time proportional to
  pattern length times path length, whatever the pattern (200 stars against a
  6,000-byte path: 8 ms). The old algorithm is kept as a test-only reference:
  150,000 random patterns built from every token kind, in both case modes,
  give the same answer under both, the fuzz harness repeats that comparison
  on every input it can afford, and `--gitignore` still matches
  `git ls-files -co --exclude-standard` exactly on this repository. Only
  `--gitignore` is affected; 1.8.0 users should upgrade.

## [1.8.0] - 2026-12-06

A hardening release: two Windows security fixes in `--exec`, terminal-safe
output, several correctness fixes found by reproducing them first, and two
new filters. Every change keeps the 1.x command line and JSON shape; the
only behaviour that moves is listed under "Changed".

### Security

- **Windows: `--exec`/`--exec-batch` no longer run a program from the current
  directory.** `CreateProcessW` was called without an application name, so its
  own search order applied and the current directory came before `PATH`: a
  `git.exe` planted in the searched tree ran instead of the real one (the class
  of CVE-2021-3013). Bare names are now resolved against `PATH` with `PATHEXT`
  and then the system directories only; `.\tool.exe` still works.
- **Windows: a file name can no longer inject a command into a batch script.**
  A `.bat`/`.cmd` target was handed to `cmd.exe`, which re-parses the line, so a
  file named `a&calc.txt` started `calc` (the "BatBadBut" class). Batch targets
  now run through an explicit `cmd.exe /d /v:OFF /s /c` with every argument
  quoted; an argument containing `%`, a quote or a line break fails that run.
- **Terminal output is neutralised.** On a terminal, control characters in
  file names and content lines (ESC and the rest of C0, DEL, the C1 range)
  are printed as `?`, so a hostile name or log line cannot retitle the window,
  clear the screen or hide output. Pipes, `--json` and `--print0` are
  byte-exact as before.

### Added

- `--gitignore`: skip what git ignores - every `.gitignore` in the tree, the
  ones between the repository root and the search root, and
  `.git/info/exclude` - with git's precedence, negation, anchoring,
  directory-only rules and `**`. Matching is a port of git's own wildmatch.
  Ignored directories are pruned, and `.git` is never entered. Opt-in; on this
  repository the output equals `git ls-files -co --exclude-standard`.
- `--older-than WHEN`: the complement of `--newer-than` (same window or date
  syntax, strictly before the cutoff). Together they select a time window, and
  an empty window is a usage error.
- Fuzzing: libFuzzer harnesses for the gitignore parser and wildmatch, the
  glob matcher, the JSON and terminal encoders and the command-line parser,
  each asserting properties (a literal pattern matches exactly itself, escaped
  JSON is valid UTF-8 with every quote escaped, ...). CI explores each for
  60 s under ASan and UBSan; every normal test build replays the seed corpus,
  so the harnesses also run under MSVC.

### Fixed

- `--exec` and `--exec-batch` could not pass any option-like argument
  (`--exec grep -n TODO` failed with "-n was not expected"): everything after
  the flag is now the command, verbatim, as documented.
- Windows: arguments starting with `/` were parsed as Windows-style options
  (`--exec cmd /c ...`, a root such as `/data`). That undocumented CLI11 mode
  is off.
- `--content` with `--max-results N` reported more than N files when several
  were being read as the limit hit; the limit is now exact in both modes and is
  applied after sorting.
- A `FileSearcher` reused after a `--max-results` search returned nothing on
  every later `search()`.
- Windows: a scan stopped early by `--max-results` could warn that paths
  "could not be read" (a stale `GetLastError`).
- Windows: every reparse point was treated as a link, which hid app execution
  aliases (`python.exe`, `winget.exe` in `WindowsApps`) and other non-link
  reparse files. Only symlinks, junctions and WSL links are links now.
- Windows: the console code page was left at UTF-8 after hyperfinder exited;
  the original page is restored on exit and on Ctrl+C.
- The one MSVC warning in the tree (C4996, `getenv`) is gone.
- `--glob`/`--exclude` on malformed UTF-8 (legal in POSIX file names): a name
  ending in a truncated sequence did not match itself, and a stray lead byte
  swallowed the wildcard after it (`\xF0*` matched nothing). A sequence now
  extends only over real continuation bytes. The first case was found while
  writing the fuzz oracle, the second by the fuzzer in its first CI run.
- CI jobs now run with a read-only token (`permissions: contents: read`).

### Changed

- An output option written *after* `--exec` is now part of the command, as the
  documentation always said; put hyperfinder's own options before the flag.

### Documentation

- The FAQ said a symlink cycle is reported as a warning; it is skipped
  silently. The README no longer lists the `FindFirstFileExW` walk (shipped in
  1.0.0) as planned, nor `.gitignore` as unsupported.

## [1.7.0] - 2026-12-03

### Added

- `--sort size` and `--sort mtime`: order results largest-first or
  newest-first instead of the default path order. Ties fall back to path
  order, so the output stays deterministic. Attributes ride along with every
  match - taken from the Windows enumerator for free, written back by the
  size/time filters when they already stat a file, and otherwise covered by
  one stat per match (never per scanned file). Because a global order needs
  every match, the cooperative early stop does not fire and `--max-results`
  truncates after the sort: it means top-N. `--sort` and `--content` are
  mutually exclusive.

## [1.6.0] - 2026-12-03

### Added

- `--exec-batch COMMAND...`: run one command with every match on its command
  line instead of one run per match. A token that is exactly `{}` fans out
  into one argument per path (`--exec-batch tar cf out.tar {}`), a token that
  only contains `{}` gets the paths joined by single spaces (textually, for
  programs that parse the string), and a template without `{}` gets the paths
  appended, xargs style. Nothing runs when there is no match. Same no-shell
  spawn and PATH lookup as `--exec`; the single command's exit status decides
  the failure report and the exit code. Mutually exclusive with `--exec` and
  the output options.

## [1.5.0] - 2026-12-03

### Added

- `--exec COMMAND...`: run a command once per match instead of printing the
  match list. `{}` in any argument becomes the path (a template without one
  gets the path appended, xargs style), the program is spawned directly
  through posix_spawnp/CreateProcessW - never through a shell, so a file named
  "x; rm -rf ~" stays an argument - and is looked up on PATH the way a shell
  would. Runs are sequential and in order; a failing command is reported on
  stderr, does not stop the remaining runs, and makes the exit code 2. In
  `--content` mode the command runs once per matching file.

## [1.4.0] - 2026-12-03

### Added

- `--type KINDS`: report directories (`d`) and links (`l`) as well as files
  (`f`), find-style in one combined word (`--type fd`). The default stays
  files only, so nothing changes for existing invocations. A matching
  directory is still descended into, a link is reported under its own name
  and never looked through without `--follow-symlinks`, and the size, time
  and content filters keep applying to regular files only.
- `--quiet`: prints nothing on either stream and answers through the exit
  code, which is what "does anything named X exist here?" in a script wants.
  The walk stops after the first match unless `--max-results` says
  otherwise, and the flag is rejected next to `--count`, `--json` and
  `--print0`.

## [1.3.0] - 2026-11-29

### Added

- `--max-results N`: the walk stops cooperatively as soon as N matches are
  recorded, so a limit over a huge tree ends the scan early instead of
  scanning everything and truncating afterwards. Name-mode output stays
  exactly at the limit; in content mode the limit counts matching files and
  never splits a file's lines.
- `--absolute`: report absolute paths. The root is resolved once, so every
  result - lines, JSON `path` fields and content hits - comes out absolute
  without converting per result.
- A container image published to GHCR with every release
  (`ghcr.io/abolfazlrwm/hyperfinder`): the binary is linked statically against
  musl and the runtime stage is an empty base, so the shipped image contains
  no packages at all. The build is smoke-run in CI on every push, gated by a
  trivy scan on critical and high findings, and accompanied by an SPDX SBOM
  release asset.
- `docs/ARCHITECTURE.md`, a map of the scan pipeline, the threading model and
  the platform handling, and `docs/FAQ.md`.

## [1.2.0] - 2026-11-26

### Added

- A man page (`man hyperfinder` after install) covering every flag, the exit
  codes, `NO_COLOR` and examples, plus shell completions for bash, zsh and
  fish. CMake installs them under the usual `share/` paths on Unix, and the
  release archives carry them next to the executable.
- CodeQL static analysis on pushes and pull requests to main, and weekly.
- A CI job that keeps the sources clang-format clean (pinned to 18.1.8, the
  version the tree is formatted with).

### Changed

- `.clang-format` now describes the style the sources actually use - short
  early-return ifs on one line, case labels indented under their switch,
  arguments packed onto as few lines as fit - instead of rules the code never
  followed; one formatter pass over the tree made the two agree.
- The release archives also carry the man page and the completions, so a
  downloaded binary documents and completes itself.

## [1.1.0] - 2026-11-26

### Added

- Release automation: pushing a `v*` tag builds, tests and publishes archives
  for Linux, macOS and Windows with a `SHA256SUMS` file, and cuts the release
  notes from the matching section of this file.
- A security policy pointing at GitHub's private vulnerability reporting.
- A coverage gate in CI: gcovr on Linux GCC, failing below 70% non-test line
  coverage.

### Fixed

- The colour end-to-end tests scrub `NO_COLOR` from the child environment, so
  a developer shell that exports it no longer fails three unrelated cases.
- LICENSE spells the copyright holder's full name.

### Changed

- The project version now tracks the release tags; it had stayed at 0.1.0
  since the first commit even though v1.0.0 was tagged in November.
- The Windows release binaries link the C++ runtime statically, so a machine
  with neither MinGW nor the VC++ redist runs them as they are.

## [1.0.0] - 2026-11-09

### Added

- Matching modes: `--glob` and `--regex` next to the default substring search,
  with the matched span coloured in all three modes.
- Size filters `--min-size` / `--max-size` (decimal `k`/`M`/`G` suffixes,
  inclusive bounds) and `--newer-than`, which accepts a relative window
  (`7d`, `12h`, `30m`, ...) or an ISO date (`YYYY-MM-DD`).
- `--content`: literal text search inside files, printed as `path:line:text`,
  with a binary-skip probe and a `--content-max-size` cap (default 16 MiB).
- Machine output: `--json` (one NDJSON object per line) and `--print0`
  (NUL-terminated records), plus `--count` for a bare number.
- Windows: the walk enumerates with `FindFirstFileExW` and folds file names in
  place, which drops the per-entry `GetFileAttributesW` and one heap
  allocation per name; the numbers are in `benchmarks/PROFILE.md`.
- CONTRIBUTING, a code of conduct, issue templates, a pull request template,
  and dependabot config.

### Fixed

- `--ext` and `--exclude` no longer swallow the positional arguments that
  follow them.
- `--newer-than` compares whole seconds instead of nanoseconds, so a
  file_time_type that cannot represent the cutoff cannot push a matching file
  past it.
- Colouring the matched span in glob and regex mode: the pattern describes the
  whole name, so highlighting the literal query painted nothing.

## [0.1.0] - 2026-10-29

Initial release. A multi-threaded tree walk with a fixed worker pool and
per-task result buffers, substring name matching, `--max-depth`, `--ext`,
`--exclude` and `--hidden` filters, a UTF-8-aware glob matcher, a CLI11 front
end, sorted deterministic output with results on stdout and the summary on
stderr, and the 0/1/2 exit codes. Ships with CMake presets (dev, release,
asan, tsan), install rules, a CMake package config, and a doctest suite that
CI runs on Linux (GCC, Clang), macOS and MSVC, with sanitizer jobs on top.
