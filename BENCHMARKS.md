# PrettyGit benchmarks

## PrettyGit vs Hunk and Lazygit

PrettyGit 0.8.0 (release build from tag), Hunk 0.23.0 (native macOS arm64
executable from hunkdiff) and Lazygit 0.68.0 (Homebrew macOS arm64 binary)
ran on the same host with Darwin 23.6.0 and Apple Git 2.39.5. Executable
sizes were 173,992, 98,404,722 and 20,954,370 bytes respectively. Launching
Hunk directly excludes the npm Node wrapper from startup and RSS. Lazygit ran
directly with a temporary config directory and an overlay that only disables
startup popups and update checks.

[Raw samples](benchmarks/lazygit-v0.68.0.json) · [Comparison script](benchmarks/compare.py)

| Measure | PrettyGit median | P95 | IQR | Hunk median | P95 | IQR | Lazygit median | P95 | IQR |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Log startup (ms) | 30.25 | 69.31 | 37.78 | 209.18 | 252.23 | 6.59 | 1242.90 | 1276.72 | 28.07 |
| Log RSS (MiB) | 2.21 | 2.53 | 0.24 | 113.70 | 114.36 | 0.55 | 26.34 | 26.70 | 0.33 |
| Idle CPU (%) | 0.00 | 0.00 | 0.00 | 3.79 | 3.81 | 0.04 | 0.00 | 0.00 | 0.00 |
| Move one commit (ms) | 0.89 | 1.13 | 0.21 | 23.02 | 24.81 | 7.29 | 3.93 | 6.08 | 1.48 |
| Confirm search (ms) | 1.22 | 1.52 | 0.18 | 19.41 | 21.10 | 1.03 | 7.70 | 9.06 | 1.01 |
| Jump to oldest after search (ms) | 87.77 | 93.62 | 4.41 | 20.67 | 22.91 | 2.93 | 9.38 | 11.97 | 1.98 |
| Unified diff startup (ms) | 30.87 | 31.55 | 0.67 | 1025.18 | 1126.34 | 28.65 | 1130.64 | 1143.38 | 8.13 |
| Unified RSS (MiB) | 2.99 | 3.09 | 0.11 | 519.02 | 533.12 | 18.58 | 26.60 | 27.08 | 0.36 |
| Previous hunk (unified) (ms) | 1.65 | 2.20 | 0.13 | 13.73 | 16.45 | 2.44 | 5.04 | 6.19 | 0.84 |
| Split diff startup (ms) | 66.91 | 68.08 | 1.83 | 1015.61 | 1071.24 | 24.52 | N/A | N/A | N/A |
| Split RSS (MiB) | 3.30 | 3.44 | 0.09 | 515.19 | 520.25 | 8.92 | N/A | N/A | N/A |
| Previous hunk (split) (ms) | 2.29 | 2.68 | 0.25 | 15.12 | 18.00 | 3.76 | N/A | N/A | N/A |
| Show commit subject (ms) | 64.82 | 66.98 | 3.68 | 1053.54 | 1252.13 | 69.54 | 1212.28 | 1224.85 | 12.11 |
| Show RSS (MiB) | 3.24 | 3.42 | 0.19 | 564.22 | 608.05 | 48.32 | 25.89 | 26.28 | 0.41 |

Each round rotated which tool ran first and reversed the order every third
round. After three warm-up rounds, each tool ran 20 times per scenario in fresh
processes using the milestone fixtures. P95 is the 19th sorted sample and IQR
uses inclusive quartiles. Reproduce from a checkout with the v0.8.0 tag,
passing the native Hunk executable, Lazygit and a new path.

```sh
python3 benchmarks/compare.py /path/to/native/hunk /path/to/lazygit /tmp/comparison.json
```

- Startup runs from launch to the first expected content in a pseudo-terminal.
  Terminal queries receive no replies, so timeouts can affect these results.
  The show target is the subject of the root commit, not the completed patch.
  Lazygit has no `show` subcommand, so its log view on the one-commit diff
  repository was timed until the subject appeared.
- Log and show use 80×24 cells. The single-branch log has 620 commits.
  PrettyGit uses `log --group-by-day`, Hunk uses `log --all` and Lazygit uses
  `log`. Search times run from Enter to the match for `commit-0400`, excluding
  typing; Lazygit ends when its search-match status appears.
- Jumping to the oldest commit after search is the one measure where PrettyGit
  is slower (87.77 ms vs 20.67 ms and 9.38 ms): PrettyGit loads the remaining
  history from Git at that point, while Hunk and Lazygit may already have it
  loaded during search, so this measures the interaction, not equivalent Git
  paging work. The landing page summary omits this row; the full table above
  keeps it.
- The TypeScript diff has 12,000 lines and 1,000 hunks. Unified uses 100×30
  cells and split uses 160×30. Hunk selects the mode explicitly, PrettyGit
  selects it by width, and Lazygit has no built-in side-by-side view so its
  split metrics are N/A. Movement (`j`) and previous hunk from the last change
  (PrettyGit PageUp, Hunk `[`, Lazygit `h` in the focused main view) measure
  time to first output, not full redraw.
- RSS samples the viewer after 15 ms of quiet following startup, excluding
  child processes. It is not peak memory. Idle CPU uses a 250 ms log sample
  and is limited by the resolution of `ps`.
- Status, separate graph and day toggles, and highlighting disabled are
  omitted because the CLIs lack matching controls for those tests.

## Milestone comparison

[Full tables with median, P95 and IQR](benchmarks/history-v0.8.md) ·
[Raw measurements and commit IDs](benchmarks/history-v0.8.json) ·
[Changelog](CHANGELOG.md)

![Median navigation time and viewer memory by milestone](benchmarks/history-v0.8.svg)

### Median results

| Measure | v0.1.0 | v0.2.0 | v0.3.0 | v0.4.0 | v0.5.0 | v0.6.0 | v0.7.0 | v0.8.0 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Binary (bytes) | 70648 | 87336 | 139128 | 155944 | 155944 | 172520 | 156824 | 173992 |
| Log startup (ms) | 26.12 | 28.90 | 57.36 | 59.53 | 57.16 | 58.23 | 56.63 | 26.13 |
| Log RSS (MiB) | 2.02 | 2.11 | 2.08 | 2.17 | 2.17 | 2.17 | 2.09 | 2.17 |
| Idle CPU (%) | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| Log j (ms) | 0.74 | 0.82 | 0.75 | 0.77 | 0.74 | 0.92 | 0.94 | 0.82 |
| Disable grouping (ms) | 0.79 | 0.93 | 0.77 | 0.77 | 0.71 | 0.92 | 0.89 | 0.81 |
| Local search (ms) | 3.11 | 4.37 | 3.73 | 3.66 | 4.41 | 5.75 | 5.78 | 5.32 |
| End across pages (ms) | 85.94 | 87.77 | 87.53 | 87.78 | 88.30 | 87.44 | 87.52 | 88.20 |
| Graph startup (ms) | 29.94 | 29.89 | 60.71 | 60.91 | 61.17 | 61.13 | 60.91 | 30.10 |
| Graph RSS (MiB) | 2.09 | 2.11 | 2.16 | 2.17 | 2.16 | 2.17 | 2.16 | 2.18 |
| Graph j (ms) | 0.23 | 0.22 | 0.23 | 0.24 | 0.24 | 0.30 | 0.31 | 0.22 |
| Status startup (ms) | N/A | 14.13 | 48.40 | 48.32 | 48.22 | 48.53 | 48.35 | 14.48 |
| Status RSS (MiB) | N/A | 2.25 | 2.28 | 2.30 | 2.30 | 2.30 | 2.19 | 2.19 |
| Unified startup (ms) | N/A | N/A | 74.68 | 74.39 | 73.99 | 75.12 | 71.96 | 29.16 |
| Unified RSS (MiB) | N/A | N/A | 2.95 | 2.97 | 2.97 | 2.94 | 2.92 | 3.06 |
| Unified PageUp (ms) | N/A | N/A | 1.04 | 1.04 | 1.04 | 1.16 | 0.68 | 0.48 |
| Unified startup, syntax off (ms) | N/A | N/A | 71.49 | 71.91 | 71.41 | 72.65 | 76.39 | 32.12 |
| Unified RSS, syntax off (MiB) | N/A | N/A | 2.95 | 2.97 | 2.97 | 2.94 | 2.92 | 3.05 |
| Unified PageUp, syntax off (ms) | N/A | N/A | 1.05 | 1.04 | 1.05 | 1.16 | 0.55 | 0.41 |
| Side-by-side startup (ms) | N/A | N/A | 79.14 | 80.74 | 81.37 | 80.89 | 78.31 | 32.39 |
| Side-by-side RSS (MiB) | N/A | N/A | 3.09 | 3.11 | 3.11 | 3.08 | 3.06 | 3.20 |
| Side-by-side PageUp (ms) | N/A | N/A | 7.58 | 7.79 | 7.53 | 7.69 | 1.03 | 0.76 |
| Inspector startup (ms) | N/A | N/A | N/A | 70.44 | 69.56 | 69.27 | 77.44 | 31.45 |
| Inspector RSS (MiB) | N/A | N/A | N/A | 2.94 | 2.94 | 2.91 | 2.92 | 2.94 |

### What changed

- Side-by-side PageUp fell from 7.69 ms in v0.6 to 1.03 ms in v0.7
  and 0.76 ms in v0.8. The earlier single-session slowdown did not
  repeat here. This suite times one jump per fresh session, whereas the
  original hunk benchmark timed seven consecutive jumps in one process.
- From v0.7 to v0.8 median viewer RSS grew by 0.08 MiB in the log and
  0.14 MiB in both highlighted diffs. The stripped executable grew by
  17,168 bytes. These measurements do not identify a particular allocation.
- The log opened about 30 ms sooner in v0.8. This is consistent with the
  removal of a blocking 30 ms background-color probe. The PTY sends no
  color response, so real terminals may show a smaller difference.
- Across versions the highest measured P95 for side-by-side PageUp was
  8.59 ms, within the 16 ms redraw target. End loads additional history
  from Git and took 88.20 ms at the median in v0.8.

### Reproduce the historical run

From a checkout containing the trusted local annotated tags `v0.1.0` through
`v0.8.0`, run the same scripts from this checkout for all builds. The runner
executes each tag's Makefile in a temporary directory. It leaves the working
tree and its executable alone. Choose a new output filename for each run.

```sh
python3 benchmarks/history.py /tmp/prettygit-run.json
python3 benchmarks/report.py /tmp/prettygit-run.json
```

The second command writes Markdown and SVG beside the JSON. Python 3.8+,
Git, Make, a C17 compiler, ncurses, tar, ps and /usr/bin/time are required.
Older runs used different methods. Compare versions within one run.

### Shared protocol

- Apple Clang 16.0.0, Git 2.39.5, Darwin 23.6.0 arm64. Release builds use
  `cc -std=c17 -O2 -g -Wall -Wextra` and strip the linked executable.
  Reported tags identify source revisions even if the embedded version differs.
- Three warm-up rounds, then 20 measured rounds in alternating forward and
  reverse order. Each scenario starts a fresh process in an xterm-256color
  PTY, using the same fixtures, UTC and a UTF-8 locale. Keys in one scenario
  share a session. No integration suite runs in parallel.
- Startup includes process launch through the first expected subject, path
  or code marker. Movement and PageUp run to the first response byte. Search,
  grouping and paging run to an expected result or status. These times include
  PTY scheduling and exclude terminal painting. They do not isolate internal
  rendering time or simulate continuous trackpad scrolling.
- Log and graph use 80×24, 620 commits, 500 initially loaded, explicit
  `--group-by-day` on every tag. The log sequence moves down, disables grouping,
  searches for commit 400, clears the query and jumps to the oldest commit
  (10,000-character subject). The graph uses the same linear history.
- Status uses 5,000 untracked files. Diff uses 1,000 changes spaced 12 lines
  apart in a 12,000-line TypeScript file. PageUp follows a jump to the last
  hunk. Unified runs at 100×30 with syntax on and off, side-by-side at 160×30
  with syntax on. The inspector opens the root commit containing that file.
- Each launch checks expected content and a clean exit with terminal
  restoration. A missing marker, timeout or failed process stops the run.
  N/A means the view had not shipped yet.
- Viewer RSS is sampled with ps after startup and 15 ms of quiet. CPU uses
  the change in ps process time over 250 ms, so small values can round to
  zero. Git peak RSS is measured separately once per round with /usr/bin/time
  on the equivalent log query. It is shared across versions. No process-tree
  peak was measured.
- P95 is the 19th sorted value out of 20. IQR is the difference between
  the interpolated 75th and 25th percentiles. Binary size is measured once.
  Treat small differences and tail estimates cautiously.

## Earlier measurements

The v0.1–v0.5 results were recorded on 2026-12-15. The [v0.7 comparison](#v07-internal-consolidation)
includes a separate hunk navigation benchmark. The [v0.8 comparison](#v08-ui-polish)
covers redraw latency and viewer memory in the log and both diff layouts.
Run the standard suite with

```sh
make release
make bench        # or: python3 benchmarks/bench.py ./prettygit
```

## Platform and method

| Item | Value |
| --- | --- |
| Machine / OS | macOS 14.8.3 (23.6.0), arm64 |
| Compiler / build | Apple Clang 16.0.0, `make release` (stripped) |
| Make | GNU Make 3.81 |
| Git | 2.39.5 (Apple Git-154) |
| Terminal for TUI runs | pty 80x24, `TERM=xterm-256color` |

Log fixture (generated by `benchmarks/bench.py`, deleted afterwards unless
`--keep-fixture` is passed): a repository with 620 commits created with
`git commit-tree` (empty tree, hourly timestamps ending near the run time,
branch `bench-feature` at commit 100, tag `vbench` at HEAD). The oldest
commit has a 10,000-character subject (pathological long-line case).
The first page (500 commits) is what the log viewer loads initially.
For the status measurement the same fixture then gains 5,000 untracked
files in its root.

- Binary size: size of the stripped release executable.
- First frame: 7 warm pty runs; spawn to the newest commit subject
  appearing in pty output. For status: median of 3 runs to the first
  untracked entry.
- Viewer RSS: `ps -o rss` of the viewer process while idle (median).
- Git RSS: `/usr/bin/time -l` maximum resident set size of the equivalent
  first-page `git log` query, run separately.
- Idle CPU: viewer process times from `ps` over a 2 s idle window.
- Key latency: pty write to first output byte. `j` is redraw-only;
  `r` additionally re-runs the Git query, so it is not a redraw measure.

## Log view results (v0.1 baseline, re-measured for v0.5)

| Metric | Target (SPEC §10) | Measured | Verdict |
| --- | --- | --- | --- |
| Stripped binary | < 1 MiB | 155,944 bytes (0.149 MiB) | PASS |
| First usable frame | < 100 ms | median 94.8 ms (min 78.8, max 98.8; 7 runs) | PASS |
| Viewer RSS, 500 commits | < 10 MiB | median 2.34 MiB | PASS |
| Git subprocess RSS (first page) | measured separately | 5.48 MiB (`time -l` max resident) | reported |
| Redraw (`j` key-to-output via pty) | < 16 ms | median 1.1 ms (7 samples, incl. harness) | PASS |
| Refresh (`r` key-to-output via pty) | — (includes Git) | median 69.2 ms (7 samples) | reported |
| Idle CPU | near 0% | 0.00% over 2 s | PASS |

## Status view results (v0.2)

| Metric | Measured |
| --- | --- |
| Viewer RSS, 5,000 untracked entries (`ps`, median of 3) | 2.08 MiB |
| Status first frame (spawn to first entry, median of 3) | 43.1 ms |

## Diff view results (v0.3)

Fixture addition: a tracked 600-line TypeScript file with every third line
changed (200 changed lines), measured spawn-to-first-changed-line in a pty
(metadata query + asynchronous patch load), medians of 3 runs each:

| Mode | First frame (median) |
| --- | --- |
| Highlighted (default) | 52.2 ms |
| `--no-highlight` | 51.1 ms |

The difference is within run-to-run noise on this machine; highlighting
costs no measurable first-frame time at this fixture size. Only the
selected file's patch is loaded (16 MiB cap, cancellable worker); the
file-list metadata model shares the 16 MiB / 250,000-entry bounds.

## Commit inspector results (v0.4)

`prettygit show HEAD` on the same fixture (after the diff section above,
HEAD is the `bench src` commit), medians of 3 runs:

| Metric | Measured |
| --- | --- |
| Inspector first frame (spawn to header subject) | 56.0 ms |
| Inspector viewer RSS (`ps`) | 1.91 MiB |

Compared with earlier milestones the viewer RSS stays in the same
~2 MiB band (log 2.34 MiB, status 2.08 MiB, inspector 1.91 MiB); no
memory regression from reusing the diff engine for the inspector.
Redraw at the bottom of a 60k-line single hunk (30k lines replaced)
measured 2.2 ms median per keypress in a separate pty probe, well
under the 16 ms redraw target, so no lexer-state caching was needed.
Startups measured through the pty harness include up to 30 ms of
OSC 11 theme-detection timeout when the harness does not answer the
terminal background query (real terminals answer immediately or
`COLORFGBG` short-circuits it).

Status model limits (enforced, fail visibly when exceeded): 16 MiB maximum
`git status` output capture and 250,000 retained grouped entries
(`src/status_query.h`, `src/status_model.h`). A file changed in both the
index and the worktree is retained as two grouped entries.

### Limitations of the v0.1–v0.5 measurements

- Viewer and Git RSS are measured separately. A process-tree peak was not
  captured because the Git child exits before the first frame renders;
  summing the two figures is an upper bound, not a measured peak.
- First-frame latency includes pty/process spawn overhead in the harness.
- Measurements are macOS/arm64 only. Linux ncursesw is detected at build
  time but was not benchmarked; do not compare sanitizer builds against
  these release numbers.

## v0.7 Internal consolidation

Median PageUp latency near the end of a 1,000-hunk patch fell from
**22.29 ms to 1.66 ms**, below the 16 ms redraw target. Idle log RSS
rose by 0.05 MiB. Each revision was benchmarked once on Darwin 23.6.0
arm64 with Apple Clang 16.0.0, Git 2.39.5 and a stripped C17 release
build (`-O2`). Small differences may reflect run-to-run variation.

| Metric | Before (`80ef3d5`) | After (`a91858b`) |
| --- | ---: | ---: |
| PageUp near the end of the patch | 22.29 ms | 1.66 ms |
| Stripped binary | 172,520 bytes | 156,824 bytes |
| Log first frame, median (min–max) | 93.5 ms (67.6–99.2) | 92.6 ms (73.6–95.9) |
| Idle log RSS, 500 commits | 2.17 MiB | 2.22 MiB |
| Idle CPU over 2 s | 0.00% | 0.00% |
| Log redraw with `j`, median (min) | 0.9 ms (0.6) | 0.7 ms (0.6) |
| Log refresh with `r` including Git, median (min) | 64.6 ms (62.1) | 64.7 ms (60.2) |
| Git peak RSS, separate first-page query | 5.19 MiB | 5.50 MiB |
| Status RSS, 5,000 untracked files | 2.05 MiB | 2.09 MiB |
| Status first frame | 43.5 ms | 43.4 ms |
| Diff first frame with highlighting | 53.3 ms | 51.2 ms |
| Diff first frame with `--no-highlight` | 52.8 ms | 51.8 ms |
| Inspector first frame | 58.6 ms | 56.6 ms |
| Inspector RSS | 1.72 MiB | 1.70 MiB |

The standard suite used the 80×24 PTY and fixtures described above.
Log timings and viewer RSS use seven samples each. Status, diff and
inspector results are medians of three runs. Viewer and Git RSS were
sampled separately. The combined process-tree peak remains unknown.

The navigation test used a 160×30 PTY with a loaded, highlighted
side-by-side TypeScript diff. It changed every twelfth line in a
12,000-line file, jumped to the last hunk and timed seven PageUp
keypresses. Latency measures time to the first output byte, including
scheduling. Terminal painting time is outside this measurement.

### Reproduce the comparison

Run from the repository root. Both builds use the same benchmark scripts
from `29a7258`, which introduced [hunks.py](benchmarks/hunks.py).
The temporary directory retains both builds for inspection.

```sh
work=$(mktemp -d)
git archive 29a7258 benchmarks | tar -x -C "$work"
for rev in 80ef3d5 a91858b; do
    mkdir "$work/$rev"
    git archive "$rev" | tar -x -C "$work/$rev"
    make -C "$work/$rev" release || exit 1
    python3 "$work/benchmarks/bench.py" "$work/$rev/prettygit"
    python3 "$work/benchmarks/hunks.py" "$work/$rev/prettygit"
done
```

### Regression tests added in v0.7

- [Unit tests](tests/test_prettygit.c) cover Git process cancellation
  (`test_git_process`), replacement of an in-flight patch request
  (`test_diff_worker`) and side-by-side row alignment around missing
  final newlines (`test_diff_layout`).
- [PTY integration tests](tests/integration.py) in `test_diff` check that
  additions remain visible after a missing-newline marker and that the
  first search can match text found only in the patch.

## v0.8 UI polish

The median log redraw stayed at 1.1 ms. PageUp in the side-by-side diff
took 0.52 ms longer, while the unified diff used 0.24 MiB more memory.
All three medians stayed below the 16 ms redraw target. Each build ran
once, so the differences may include scheduling and run-to-run variation.

| Median | v0.7 (`61b76b4`) | v0.8 (`363b33c` plus help edits) |
| --- | ---: | ---: |
| Log, `j` at 80×24 | 1.1 ms | 1.1 ms |
| Log RSS, 500 loaded commits | 2.06 MiB | 2.14 MiB |
| Unified, PageUp at 100×30 | 1.56 ms | 1.16 ms |
| Unified RSS | 2.95 MiB | 3.19 MiB |
| Side-by-side, PageUp at 160×30 | 1.83 ms | 2.35 ms |
| Side-by-side RSS | 3.33 MiB | 3.22 MiB |

Both builds used `make release` (C17, `-O2`, stripped), Apple Clang 16.0.0,
Git 2.39.5 and Darwin 23.6.0 arm64. Run the same v0.8 scripts against
each binary with `python3 benchmarks/bench.py /path/to/prettygit` and
`python3 benchmarks/hunks.py /path/to/prettygit`. The log used each
version's defaults, including day grouping in v0.8.

The log used seven launches on a warm 620-commit fixture. Each diff used
seven PageUp events near the end of one loaded 1,000-hunk TypeScript patch
with highlighting on. Latency runs from the keypress to the first PTY
output byte in `xterm-256color`. It excludes terminal painting and does
not measure sustained trackpad scrolling. RSS samples cover the viewer
alone, once per log launch or after each diff redraw.

The PTY tests `test_log_redraw` and `test_patch_redraw` check that Git's
trace stops growing after the initial load during local navigation,
search and resize. Rendering draws only visible rows. Diff layout still
uses hunk metadata for gutter widths and may advance syntax state from
the start of the first visible hunk.
