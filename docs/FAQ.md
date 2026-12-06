# FAQ

Short answers to the questions that actually come up. If yours is not here,
[Discussions](https://github.com/Abolfazlrwm/hyperfinder/discussions) is the
right place for it.

## Why another file finder?

The gap hyperfinder fills is specific: a single static binary that behaves the
same on Windows, Linux and macOS, with real UTF-8 on Windows (a Persian file
name is not a mojibake there), parallel traversal by default, and output
contracts (`--json`, `--print0`, exit codes) that scripts can rely on. GNU
`find` predates all of that and does not use more than one core; other modern
finders treat Windows as a port. If none of those things matter to you, an
existing tool probably serves you fine - that is an honest answer, not an
argument.

## Why are symlinks not followed by default?

Because the default must never be a scan that does not end. A symlink (or a
Windows junction) pointing back at an ancestor turns an unguarded walk into an
infinite loop. With `--follow-symlinks` the walk records every directory it
reaches - canonicalised through the OS on Windows, which resolves junctions
too - and silently skips a directory it has already reached instead of
recursing into it again. A cycle is not an error, so it is not reported.

## Why is case folding ASCII-only?

Three reasons, in order: correctness (folding bytes inside a multi-byte UTF-8
sequence can corrupt the match or the name), predictability (Turkish i, German
sharp s and friends change with the locale; ASCII folding changes with
nothing), and speed (the query folds once, the fold is a branch on two
comparisons per byte in the hot path). `--case-sensitive` exists when the
distinction matters.

## How does `--max-results` interact with threads?

The walk checks the limit cooperatively: once enough matches are recorded, no
new directory work starts, and workers already inside a directory stop
between entries. Directories and files in flight when the flag goes up may
still add a few matches; the merge sorts them and keeps exactly the limit, in
path order. In content mode the limit counts matching files, not matching
lines: a dropped file takes all of its lines with it, and a kept file keeps
all of them, so no file is ever split in half.

## Why does the summary go to stderr?

So `hyperfinder ... > results.txt` captures exactly the results and nothing
else, and `hyperfinder ... | wc -l` counts matches, not decorations. The
summary, warnings and errors all follow the same rule: stdout is data,
stderr is commentary.

## What do the exit codes mean, exactly?

`0` - the search ran and found at least one match. `1` - the search ran and
found nothing; not an error, so `hyperfinder x || echo none` is wrong and
`hyperfinder x; [ $? -le 1 ]` is right. `2` - the search could not run (bad
usage, unreadable root): stdout stays empty, the reason is on stderr.

## Is there a container image?

Yes - `ghcr.io/abolfazlrwm/hyperfinder`, tagged with the release version and
`latest`, built and vulnerability-scanned by CI for every release:

```bash
docker run --rm -v "$PWD:/scan:ro" ghcr.io/abolfazlrwm/hyperfinder:latest --count --ext log /scan
```

The container runs as an unprivileged user and carries the man page and the
completions alongside the binary.

## How do I add a flag?

The path is deliberately short, and every step has a test for it:
`Options` gets a field (a plain aggregate, nothing clever), `src/cli.cpp`
declares it in the CLI11 app and wires it in, `considerEntry` or the output
layer honours it, and the README, the man page (`docs/hyperfinder.1`) and the
three completion scripts learn it. `docs/ARCHITECTURE.md` describes where each
decision belongs.
