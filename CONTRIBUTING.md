# Contributing to hyperfinder

Thanks for considering a contribution! This project follows a few simple
rules that keep it healthy. Please read this before opening a pull request.

## How to contribute

1. **Open an issue first** for anything bigger than a typo — describe the
   problem or the feature so we can agree on the approach before code is written.
2. **Fork the repo** and create a topic branch from `main`:
   `git checkout -b feat/my-change`
3. **Make your change** with focused commits (one logical change per commit).
4. **Add or update tests** for anything you change. A fix without a test
   that reproduces the bug will likely be asked for one.
5. **Run the checks below locally** and make sure they pass.
6. **Open a pull request** with a short description: what changed, why,
   and how you tested it.

## Project setup & checks

hyperfinder builds with CMake (presets are preconfigured):

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release -V
```

Please add tests for new flags or matching modes in `tests/` and make sure
the full `ctest` suite passes. CI runs the same suite on Linux (GCC, Clang),
macOS and Windows (MSVC), so a pull request is only green when all of them are.

### Formatting

The tree is formatted with **clang-format 18.1.8** (pinned, because layout
rules drift between releases), and CI rejects any difference:

```bash
pipx install "clang-format==18.1.8"
find src include tests benchmarks fuzz \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) \
    | xargs clang-format -i
```

### Sanitizers (Linux, macOS)

```bash
cmake --preset asan && cmake --build --preset asan && ctest --preset asan
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan
```

### Fuzzing

Code that reads untrusted input - `.gitignore` files, file names, file
contents, the command line - has a libFuzzer harness in `fuzz/`. Every normal
test build replays the seed corpus (`fuzz/corpus/<target>/`); with Clang you
can explore for real:

```bash
cmake -S . -B build-fuzz -DCMAKE_CXX_COMPILER=clang++ -DHYPERFINDER_BUILD_FUZZERS=ON \
      -DHYPERFINDER_BUILD_TESTS=OFF
cmake --build build-fuzz
./build-fuzz/fuzz/fuzz_ignore -max_total_time=300 fuzz/corpus/ignore
```

A finding is a file named `crash-*`: add it to the matching corpus directory
together with the fix, so the replay test keeps it fixed.

### Adding a flag

`docs/FAQ.md` ("How do I add a flag?") and `docs/ARCHITECTURE.md` describe
where each decision belongs. A new flag is complete when it has a field in
`Options`, its CLI11 declaration and validation in `src/cli.cpp`, tests, and
an entry in the README, the man page (`docs/hyperfinder.1`) and the bash, zsh
and fish completions.

## Ground rules

- Keep the public behavior stable unless the issue explicitly calls for a change.
- Match the existing code style; don't mix reformatting with functional changes.
- Use [Conventional Commits](https://www.conventionalcommits.org/) in the imperative
  mood (`fix: ...`, `feat: ...`, `docs: ...`); the type decides the version bump
  and the CHANGELOG section.
- User-visible changes get a line in `CHANGELOG.md`; the release notes are cut
  from it.
- New dependencies need a justification in the PR description.

## Reporting bugs

Use the bug report issue template and include reproduction steps, the
expected behavior, and your environment. The more reproducible the report,
the faster the fix.
