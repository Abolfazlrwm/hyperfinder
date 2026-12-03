# Changelog

Notable changes to hyperfinder, newest first. Within 1.x the command line and
the JSON shape are stable; breaking changes, if they ever happen, land in a
2.0 and are called out here. The CMake package uses SameMajorVersion, so a
consumer asking for 1.x never silently gets 2.x.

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
