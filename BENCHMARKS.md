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

The benchmark table on the site shows PrettyGit 1.3.0 medians from the
[v1.3 history-suite run](#v13-persistent-configuration); the full cross-tool
table below remains the published run against PrettyGit 0.8.0.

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

[Full tables with median, P95 and IQR](benchmarks/history-v1.3.md) ·
[Raw measurements and commit IDs](benchmarks/history-v1.3.json) ·
[Changelog](CHANGELOG.md)

![Median navigation time and viewer memory by milestone](benchmarks/history-v1.3.svg)

### Median results

| Measure | v0.1.0 | v0.2.0 | v0.3.0 | v0.4.0 | v0.5.0 | v0.6.0 | v0.7.0 | v0.8.0 | v0.9.4 | v1.0.1 | v1.1.0 | v1.2.2 | v1.3.1 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Binary (bytes) | 70648 | 87336 | 139128 | 155944 | 155944 | 172520 | 156824 | 173992 | 176200 | 193096 | 211176 | 227784 | 244808 |
| Log startup (ms) | 26.96 | 28.59 | 58.67 | 59.48 | 58.13 | 58.60 | 58.08 | 27.96 | 33.13 | 31.99 | 33.12 | 33.16 | 32.20 |
| Log RSS (MiB) | 2.09 | 2.11 | 2.16 | 2.18 | 2.17 | 2.17 | 2.16 | 2.19 | 2.19 | 2.23 | 2.25 | 2.27 | 2.27 |
| Idle CPU (%) | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| Log j (ms) | 0.59 | 0.63 | 0.55 | 0.52 | 0.57 | 0.72 | 0.85 | 0.60 | 0.62 | 0.88 | 0.74 | 0.89 | 0.92 |
| Disable grouping (ms) | 0.54 | 0.63 | 0.60 | 0.51 | 0.61 | 0.69 | 0.67 | 0.57 | 0.66 | 0.80 | 0.79 | 0.79 | 0.80 |
| Local search (ms) | 3.47 | 3.76 | 3.51 | 3.16 | 3.31 | 3.75 | 3.93 | 3.58 | 3.69 | 5.29 | 5.01 | 4.92 | 5.07 |
| End across pages (ms) | 77.39 | 78.61 | 77.18 | 78.06 | 76.64 | 77.33 | 77.70 | 77.22 | 51.95 | 51.86 | 51.63 | 51.48 | 51.76 |
| Graph startup (ms) | 30.58 | 30.40 | 61.65 | 61.26 | 61.42 | 61.34 | 61.53 | 30.33 | 44.16 | 45.30 | 45.26 | 45.44 | 45.19 |
| Graph RSS (MiB) | 2.09 | 2.11 | 2.16 | 2.17 | 2.17 | 2.17 | 2.16 | 2.19 | 2.20 | 2.27 | 2.28 | 2.30 | 2.30 |
| Graph j (ms) | 0.24 | 0.25 | 0.26 | 0.26 | 0.25 | 0.33 | 0.35 | 0.25 | 0.25 | 0.32 | 0.32 | 0.32 | 0.33 |
| Status startup (ms) | N/A | 15.11 | 48.32 | 48.19 | 48.36 | 48.45 | 48.05 | 15.08 | 15.31 | 15.83 | 15.76 | 15.83 | 15.91 |
| Status RSS (MiB) | N/A | 2.25 | 2.28 | 2.30 | 2.30 | 2.30 | 2.19 | 2.19 | 2.20 | 2.20 | 2.22 | 2.23 | 2.25 |
| Unified startup (ms) | N/A | N/A | 70.18 | 70.31 | 70.51 | 70.21 | 68.38 | 29.70 | 34.90 | 35.96 | 36.24 | 41.52 | 46.46 |
| Unified RSS (MiB) | N/A | N/A | 2.97 | 2.97 | 2.97 | 2.99 | 2.92 | 3.02 | 2.98 | 2.95 | 2.96 | 3.00 | 3.14 |
| Unified PageUp (ms) | N/A | N/A | 0.91 | 0.91 | 0.92 | 0.99 | 0.56 | 0.49 | 0.48 | 0.49 | 0.49 | 0.49 | 0.47 |
| Unified startup, syntax off (ms) | N/A | N/A | 65.75 | 66.63 | 66.17 | 66.25 | 68.48 | 32.68 | 37.67 | 39.13 | 39.37 | 44.97 | 49.76 |
| Unified RSS, syntax off (MiB) | N/A | N/A | 2.95 | 2.97 | 2.97 | 2.94 | 2.92 | 3.02 | 2.98 | 2.97 | 2.98 | 3.00 | 3.17 |
| Unified PageUp, syntax off (ms) | N/A | N/A | 0.85 | 0.84 | 0.86 | 0.92 | 0.47 | 0.42 | 0.42 | 0.45 | 0.44 | 0.42 | 0.43 |
| Side-by-side startup (ms) | N/A | N/A | 70.75 | 71.60 | 72.16 | 70.96 | 68.91 | 32.67 | 38.14 | 39.56 | 39.68 | 45.38 | 50.16 |
| Side-by-side RSS (MiB) | N/A | N/A | 3.09 | 3.11 | 3.11 | 3.10 | 3.06 | 3.17 | 3.12 | 3.09 | 3.14 | 3.11 | 3.30 |
| Side-by-side PageUp (ms) | N/A | N/A | 6.48 | 6.47 | 6.49 | 6.60 | 0.85 | 0.73 | 0.65 | 0.70 | 0.69 | 0.67 | 0.63 |
| Inspector startup (ms) | N/A | N/A | N/A | 63.97 | 63.90 | 63.53 | 68.39 | 31.76 | 31.52 | 33.05 | 33.45 | 32.81 | 33.00 |
| Inspector RSS (MiB) | N/A | N/A | N/A | 2.94 | 2.94 | 2.91 | 2.92 | 2.92 | 2.94 | 3.16 | 3.11 | 3.16 | 3.20 |

### What changed

The v0.x columns are unchanged from the published v0.9 run. The v1.x
columns were measured in a single new run on 2026-12-26 (same host and
protocol; `--since v1.0 --merge`, see below) and merged into
`history-v1.3.json`, without re-measuring v0.1–v0.9. Compare the v1.x
columns within that run; deltas across the v0.9.4/v1.0.1 boundary may
include run-to-run variation. The Git subprocess peak in the merged
file is from the new run (median 5.50 MiB, P95 5.70, IQR 0.20; the
v0.9 run measured 5.41 / 5.83 / 0.25). For the earlier v0.8 → v0.9.4
changes (End-across-pages 77.22 → 51.95 ms after the single-query load
in `166c246`, flat RSS, roughly +5 ms startup) see the v0.9 columns
above and the [v0.9 section](#v09-public-release).

- Within the v1 run, log, graph, status and inspector startups are
  flat from v1.0.1 to v1.3.1 (log 31.99 → 32.20 ms, graph
  45.30 → 45.19, status 15.83 → 15.91, inspector 33.05 → 33.00), and
  End across pages stays at about 51.5–51.9 ms.
- Diff startups rose by about 10 ms across v1 (unified
  35.96 → 46.46 ms, side-by-side 39.56 → 50.16, with the larger step
  between v1.1.0 and v1.2.2), while PageUp stayed flat (unified
  0.49 → 0.47 ms, side-by-side 0.70 → 0.63). All medians remain below
  the 100 ms startup and 16 ms redraw targets.
- Viewer RSS grew slightly (log 2.23 → 2.27 MiB, unified
  2.95 → 3.14, inspector 3.16 → 3.20 from v1.0.1 to v1.3.1). The
  stripped binary grew by 51,712 bytes over the same span (file tree
  in v1.2, persistent config in v1.3, diff-layout precompute after
  v1.3), to 244,808 bytes (0.234 MiB) — still far below 1 MiB.
- Against the last v0 column (cross-run): local search reads about
  1.4 ms higher (3.69 ms in v0.9.4, 4.92–5.29 across v1.x), part of
  which may be run-to-run variation; navigation medians are otherwise
  within about 0.3 ms of v0.9.4.

### Reproduce the historical run

From a checkout containing the trusted local annotated tags `v0.1.0` through
`v0.9.4` and `v1.0.1`, `v1.1.0`, `v1.2.2`, `v1.3.1`, run the same scripts
from this checkout. The runner executes each tag's Makefile in a temporary
directory. It leaves the working tree and its executable alone. Choose a
new output filename for each run.

The published table reuses the v0.9 run for v0.x and extends it with a
fresh v1-only run, merged by `--merge`:

```sh
python3 benchmarks/history.py --since v1.0 --merge benchmarks/history-v0.9.json /tmp/prettygit-run.json
python3 benchmarks/report.py /tmp/prettygit-run.json
```

A full single-session run of every series (each at its newest patch
release, so `v0.9.5` instead of the published `v0.9.4`) is:

```sh
python3 benchmarks/history.py /tmp/prettygit-run.json
python3 benchmarks/report.py /tmp/prettygit-run.json
```

The second command writes Markdown and SVG beside the JSON. Python 3.8+,
Git, Make, a C17 compiler, ncurses, tar, ps and /usr/bin/time are required.
Older runs used different methods. Compare versions within one run;
cross-run boundaries are noted above.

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

## Post-v1.3 audit fixes (diff rendering and cancellation)

Measured 2026-12-25 on Apple M1, macOS 14.8.3 (23.6.0), arm64 with
Apple Clang, `cc -std=c17 -O2 -g -Wall -Wextra` (`make release`,
stripped), GNU Make 3.81 and Git 2.39.5. The candidate was the
uncommitted working tree on top of `e5d0e1d` (post-v1.3); before/after
runs were back-to-back on the same fixtures and terminal sizes, and
Git subprocess time/RSS were measured separately (`/usr/bin/time -l`;
scrolling frames run no Git queries). macOS/arm64 only. The v1.3
section below is unchanged history.

The `bench.py` diff first-frame limitation noted for v1.3 is fixed:
the TypeScript series now run with `--no-untracked -- src.ts`, require
3/3 samples and fail loudly (exit 1) when a series is incomplete; the
default untracked selection is measured separately. Re-run medians
(3 samples each): default selection 31.9 ms, `src.ts` highlighted
24.6 ms, `src.ts` no-highlight 24.4 ms.

Long-patch scrolling precomputes gutter widths, per-hunk row counts
and cumulative offsets per patch, plus bounded lexer checkpoints
(at most 4,096, ≈224 KiB on 64-bit; allocation failure falls back to
scanning from the hunk start). Frame times below are 40 alternating
`j`/`k` frames after patch load on 12,000-line TypeScript fixtures
(one long hunk: every 6th line changed; many short hunks: every 12th
line changed), unified 100×30 and side-by-side 160×30, at the end of
the patch:

| Long hunk, end of patch | Before median (ms) | After median (ms) | Before P95 (ms) | After P95 (ms) |
| --- | ---: | ---: | ---: | ---: |
| Unified, highlighting | 6.79 | 1.30 | 9.66 | 1.61 |
| Side-by-side, highlighting | 10.25 | 1.77 | 12.78 | 2.42 |
| Unified, no highlighting | 1.44 | 0.99 | 1.50 | 1.41 |
| Side-by-side, no highlighting | 2.67 | 1.41 | 2.77 | 2.01 |

At the start of the patch and for many short hunks the before/after
medians are unchanged within run-to-run noise (about 0.6–2.5 ms);
every configuration stays well under the 16 ms redraw target. Viewer
RSS stayed in the same ≈3.5–4.2 MiB band in both builds (single `ps`
samples, within noise). The equivalent `git diff` queries peaked at
≈8.1 MiB RSS and ≈0.01–0.02 s, measured separately.

Patch cancellation now wakes the worker through the Git poll loop
(self-pipe, latest request wins, at most one pending). With a silent,
slowed Git shim, input to the first output byte of the new selection
(median of 9 runs) fell from 84.84 ms to 0.77 ms.

Reproduce with:

```sh
make release
make -s build/test_prettygit && ./build/test_prettygit
make sanitize
python3 benchmarks/bench.py ./prettygit
```

## v1.3 Persistent configuration

Measured 2026-12-24 on Apple M1, macOS 14.8.3 (23J220), Darwin 23.6.0,
arm64 with Apple clang 16.0.0 (clang-1600.0.26.6), `cc -std=c17 -O2 -g
-Wall -Wextra` (`make release`, stripped), GNU Make 3.81 and Git
2.39.5 (Apple Git-154). The candidate was the clean `50da60e8f`
tree (`50da60e8fb5a92af23e9e829266632acd7982554`); the `v1.2.2`
baseline was built from its tag (`1410b1f`) in a temporary directory
and both binaries were measured back-to-back in the same session with
the standard suite (`bench.py`/`hunks.py`). All runs isolated config
by exporting `XDG_CONFIG_HOME` to an empty temporary directory with
`~/.config/prettygit` absent, so these numbers measure the no-config
path. An existing config costs one bounded read of at most 64 KiB plus
its parse, which is not separately measured here.

`make test` passed completely on the candidate: 1,165 unit checks and
677 integration checks, 0 failures. `make sanitize` passed 1,165
ASan/UBSan unit checks and 68 quick integration checks with no
findings; LeakSanitizer is disabled on macOS by the Makefile.

| Measure | v1.2.2 | v1.3 candidate | Change |
| --- | ---: | ---: | ---: |
| Binary (bytes) | 227,784 | 228,072 | +288 |
| Log first frame, median (min–max, ms) | 58.2 (33.2–338.4) | 69.8 (65.6–350.7) | +11.6 |
| Log RSS (MiB) | 2.36 | 2.44 | +0.08 |
| Idle CPU, 2 s (%) | 0.00 | 0.00 | 0.00 |
| Log `j`, median/min (ms) | 1.0/0.3 | 1.4/0.6 | +0.4 |
| Log `r` incl. Git, median/min (ms) | 61.5/30.9 | 71.4/60.8 | +9.9 |
| Git subprocess RSS, query equivalent (MiB) | 6.48 | 5.31 | -1.17 |
| Status first frame / RSS | 13.5 ms / 2.19 MiB | 11.5 ms / 2.20 MiB | -2.0 ms / +0.01 MiB |
| Unified PageUp / RSS | 1.31 ms / 3.30 MiB | 1.58 ms / 3.19 MiB | +0.27 ms / -0.11 MiB |
| Side-by-side PageUp / RSS | 1.91 ms / 3.55 MiB | 1.90 ms / 3.66 MiB | -0.01 ms / +0.11 MiB |
| Inspector first frame / RSS | 28.9 ms / 2.31 MiB | 26.3 ms / 2.16 MiB | -2.6 ms / -0.15 MiB |
| Diff first frame probe, median (min–max, ms)† | 27.5 (26.6–34.2) | 28.0 (26.5–85.7) | +0.5 |

† Supplemental probe with a different fixture marker
(`file-00000.txt`, 7 runs), included because the standard `bench.py`
diff first-frame hl/no-hl rows are not printed for either binary:
`bench.py` is incompatible with the untracked-files default since
v1.2.2 (the 5,000-untracked fixture opens `file-00000.txt` while the
harness waits for a marker in the absent `src.ts`). This is a known
pre-existing harness limitation, not a regression; updating `bench.py`
is future work and was not changed for this milestone.

History-suite candidate run. `python3 benchmarks/history.py --candidate
HEAD --last 3 <json>` ran on the candidate (3 warm-ups + 20 measured
runs, 1m35s). The most recent baseline in that run is `v0.3.0`
(incidental, as for v1.2), so these numbers are not directly comparable
with the `v1.2.2` standard-suite column above. Candidate medians:
binary 228,072 bytes; log startup 34.05 ms (P95 39.17, IQR 7.69); log
RSS 2.27 MiB; idle CPU 0.00%; log `j` 1.03 ms; disable grouping
1.31 ms; local search 4.70 ms; End across pages 61.84 ms; graph
startup 46.23 ms / RSS 2.30 MiB / `j` 0.30 ms; status startup
15.14 ms / RSS 2.25 MiB; unified startup 40.49 ms / RSS 3.02 MiB /
PageUp 0.45 ms; unified no-syntax 41.82 ms / 3.05 MiB / 0.40 ms;
side-by-side startup 42.50 ms / RSS 3.17 MiB / PageUp 0.62 ms;
inspector startup 31.24 ms / RSS 3.23 MiB. Shared Git subprocess peak:
median 5.46 MiB, P95 5.89 MiB, IQR 0.20 MiB.

All SPEC §10 targets pass on the candidate: binary 0.218 MiB (< 1),
first frame 69.8 ms (bench.py) and median startup ≤ 46.23 ms
(history.py) < 100, log RSS 2.44 MiB (< 10), diff RSS ≤ 3.66 MiB
(< 30), redraw ≤ 1.90 ms (< 16), idle CPU 0.00%. The log first-frame
and `r` deltas versus v1.2.2 are within historical run-to-run variation
(historical bench.py medians 58.9–69.8 ms; max code times around
350 ms in both builds); no regression is confirmed.

Accepted deviations and limits:

- **Binary +288 bytes** for the bounded config parser and new CLI
  options, to 0.218 MiB — still far below the 1 MiB target.
- **Measurements are macOS/arm64 only**, and the standard numbers use
  the no-config path (empty `XDG_CONFIG_HOME`). With a config file
  present, startup adds one bounded read of at most 64 KiB plus parsing;
  that path is covered by tests but not separately timed here.
- **`bench.py` diff hl/no-hl rows are unavailable** for either binary
  because of the pre-existing harness incompatibility described above;
  the supplemental `file-00000.txt` probe is reported instead.
- **First-frame tails are noisy** in both builds (log candidate max
  350.7 ms, baseline max 338.4 ms; supplemental diff probe candidate
  max 85.7 ms, baseline max 34.2 ms); medians are unaffected.

Reproduce with:

```sh
make release
python3 benchmarks/bench.py ./prettygit
python3 benchmarks/hunks.py ./prettygit
python3 benchmarks/history.py --candidate HEAD --last 3 /tmp/history.json
```

For the v1.2.2 baseline, build tag `1410b1f` in a temporary directory
and run the same `bench.py`/`hunks.py` commands back-to-back.

## v1.2 Hierarchical file tree

Measured 2026-12-23 on Apple M1, macOS 14.8.3 (23.6.0), arm64 with
Apple Clang 16.0.0, `-std=c17 -O2 -g` (`make release`, stripped), GNU
Make 3.81 and Git 2.39.5. The candidate was the uncommitted v1.2
working tree on `feature/v1.2-hierarchical-file-tree` (binary 227,720
bytes) measured with the standard suite (`bench.py`/`hunks.py`); as in
v1.1, `history.py --candidate` takes a git ref and cannot measure a
dirty tree, so do not compare these numbers directly with the
published `history.py` tables. The `v1.1.0` baseline was built from
its tag in a temporary directory and measured back-to-back in the
same session; small latency deltas are within run-to-run variation.

| Measure | v1.1.0 | v1.2 candidate | Change |
| --- | ---: | ---: | ---: |
| Binary (bytes) | 211,176 | 227,720 | +16,544 |
| Log first frame, median (ms) | 67.6 | 69.2 | +1.6 |
| Log RSS (MiB) | 2.45 | 2.50 | +0.05 |
| Idle CPU, 2 s (%) | 0.00 | 0.00 | 0.00 |
| Log `j` (ms) | 1.4 | 1.4 | 0.0 |
| Log `r` incl. Git (ms) | 71.1 | 70.8 | -0.3 |
| Status first frame / RSS | 11.7 ms / 2.17 MiB | 11.4 ms / 2.23 MiB | -0.3 ms / +0.06 MiB |
| Diff first frame hl / no-hl (ms) | 25.2 / 24.2 | 24.2 / 24.0 | -1.0 / -0.2 |
| Unified PageUp / RSS | 1.98 ms / 3.22 MiB | 1.51 ms / 3.23 MiB | -0.47 ms / +0.01 MiB |
| Side-by-side PageUp / RSS | 2.75 ms / 3.58 MiB | 2.53 ms / 3.56 MiB | -0.22 ms / -0.02 MiB |
| Inspector first frame / RSS | 25.4 ms / 2.08 MiB | 24.8 ms / 2.14 MiB | -0.6 ms / +0.06 MiB |

All SPEC §10 targets pass on the candidate: binary 0.217 MiB (< 1),
every median startup < 100 ms, log RSS 2.50 MiB (< 10), diff RSS
≤ 3.56 MiB (< 30), redraw ≤ 2.53 ms (< 16), idle CPU 0.00%.
`make sanitize` passed during development with 823 ASan/UBSan unit
checks and 53 quick integration checks and no findings; after a final
one-line review fix to the row-reservation failure path, the unit
suite (823 checks) and the targeted diff integration tests (73
checks) were rerun with no failures. The full integration suite
passed 513 checks before that fix.

History-suite candidate run. The same release commit (`a34eb11`) was
also measured with the shared protocol
(`history.py --candidate a34eb11 --last 3`, 3 warm-ups + 20 measured
rounds); `--last 3` is the smallest value that reaches the
diff/inspector scenario gates for the candidate, and the
v0.1.0–v0.3.0 baselines it also measures are incidental. Candidate
medians: binary 227,720 bytes, log startup 32.79 ms, log RSS
2.28 MiB, log `j` 0.97 ms, local search 6.31 ms, unified startup
34.88 ms, side-by-side startup 36.09 ms, inspector startup 31.27 ms.
These are the medians shown in the README and site comparison
tables. Timing caveats for the comparison tables: the PrettyGit search
figure includes typing the query and ends on the search status, while
the Hunk/Lazygit medians from the earlier cross-tool run were timed
from Enter to the match. Lazygit has no built-in side-by-side diff
view and no `show` subcommand, so its log view was used for the
commit-subject measurement.

Patch candidate run. The v1.2.1 fix candidate (`e940813` plus this
documentation) was measured with the standard suite on the same host
and method as the bench.py runs above (7 runs; not comparable with
the history.py tables). Binary 227,784 bytes (+64 vs v1.2.0).
Medians: log first frame 59.0 ms, log RSS 2.53 MiB, idle CPU 0.00%,
log `j` 1.0 ms, log `r` incl. Git 52.1 ms, status (5,000 untracked)
13.7 ms / 2.38 MiB, diff first frame hl/no-hl 30.6/29.4 ms,
inspector 29.7 ms / 2.19 MiB, unified PageUp 1.03 ms / RSS
3.39 MiB, side-by-side PageUp 1.73 ms / RSS 3.88 MiB. All SPEC §10
targets pass; deltas vs the v1.2.0 bench.py run are within
run-to-run variation (first-frame tails remain noisy: candidate
max 358.6 ms).

Accepted deviations and limits:

- **Binary growth pays for the tree.** The stripped binary grew by
  16,544 bytes (+7.8%) for the tree builder and node rendering, to
  0.217 MiB — still far below the 1 MiB target.
- **First-frame tails are noisy** in both builds (candidate max
  363.8 ms, baseline max 215.3 ms over 7 log runs); medians are
  unaffected.
- **The standard fixtures do not exercise a many-file deep diff.**
  The diff scenarios use a single changed file, so tree rebuild and
  redraw cost on large deep changesets are not measured here; they
  are covered functionally by the unit and integration tests.
- Measurements are macOS/arm64 only, as above.

Reproduce with:

```sh
make release
python3 benchmarks/bench.py ./prettygit
python3 benchmarks/hunks.py ./prettygit
```

## v1.1 Live refresh

Measured 2026-12-23 on Apple M1, macOS 14.8.3 (23.6.0), arm64 with
Apple Clang 16.0.0, `-std=c17 -O2 -g` (`make release`, stripped), GNU
Make 3.81 and Git 2.39.5. The candidate was the v1.1 tree (commit
`becab96` plus the on-demand `dlopen` delta) measured with the
standard suite (`bench.py`/`hunks.py`); `history.py --candidate`
takes a git ref and cannot measure a dirty tree, so do not compare
these numbers directly with the published `history.py` tables. The
`v1.0.1` baseline was built from its tag in a temporary directory and
measured in an earlier pass the same day; small latency deltas are
within run-to-run variation.

| Measure | v1.0.1 | v1.1 candidate | Change |
| --- | ---: | ---: | ---: |
| Binary (bytes) | 193,096 | 211,176 | +18,080 |
| Log first frame, median (ms) | 68.4 | 58.9 | -9.5 |
| Log RSS (MiB) | 2.41 | 2.27 | -0.14 |
| Idle CPU, 2 s (%) | 0.00 | 0.00 | 0.00 |
| Log `j` (ms) | 1.3 | 1.4 | +0.1 |
| Log `r` incl. Git (ms) | 74.0 | 59.6 | -14.4 |
| Status first frame / RSS | 11.3 ms / 2.22 MiB | 11.8 ms / 2.17 MiB | +0.5 ms / -0.05 MiB |
| Diff first frame hl / no-hl (ms) | 24.5 / 24.7 | 23.9 / 23.7 | -0.6 / -1.0 |
| Unified PageUp / RSS | 1.57 ms / 3.22 MiB | 1.29 ms / 3.11 MiB | -0.28 ms / -0.11 MiB |
| Side-by-side PageUp / RSS | 2.18 ms / 3.44 MiB | 1.64 ms / 3.27 MiB | -0.54 ms / -0.17 MiB |
| Inspector first frame / RSS | 24.5 ms / 2.20 MiB | 23.8 ms / 2.17 MiB | -0.7 ms / -0.03 MiB |

Watch probe on the candidate (log view, medians of 3): startup to
first frame 53.7 ms with `--watch` vs 31.3 ms without; viewer RSS
4.23 MiB vs 2.03 MiB; idle CPU 0.00% over 2 s in both modes. An
external commit became visible a median 632.1 ms after `git commit`
finished (range 630.8–634.2 ms), matching the fixed trailing 500 ms
debounce plus FSEvents delivery.

All SPEC §10 targets pass on the candidate: binary 0.201 MiB (< 1),
every median startup < 100 ms, log RSS 2.27 MiB (< 10), diff RSS
≤ 3.27 MiB (< 30), redraw ≤ 1.64 ms (< 16), idle CPU 0.00%.
`make sanitize` passed with 740 ASan/UBSan unit checks and 53 quick
integration checks (including the watch smoke tests) and no findings;
the full integration suite passed 504 checks with 0 failures.

Accepted deviations and limits:

- **Framework RSS is paid only with `--watch`.** CoreServices and
  CoreFoundation are loaded via `dlopen` when watch mode is activated
  and closed on teardown, so with `--watch` off the candidate RSS
  matches the baseline (log 2.27 vs 2.41 MiB). In the probe, watch-on
  RSS was 4.23 MiB vs 2.03 MiB off (framework pages), still far below
  the limits. An earlier pass with the framework statically linked had
  shown about +1.7 MiB even with `--watch` off; `dlopen` removes that.
- **First-frame tails are noisy** in both builds (candidate max
  392.3 ms, baseline max 223.0 ms over 7 log runs); medians are
  unaffected.
- **Linux inotify is not runtime-measured here.** Measurements are
  macOS/arm64 only, as above; the inotify backend was syntax-checked
  locally and its runtime behavior is covered by Linux CI.

Reproduce with:

```sh
make release
python3 benchmarks/bench.py ./prettygit
python3 benchmarks/hunks.py ./prettygit
```

## v1.0 release candidate

Measured 2026-12-20 on Apple M1, macOS 14.8.3 (23.6.0), arm64 with the
[shared protocol](#shared-protocol). `history.py --candidate HEAD` measured
the release candidate at `e01509e5ebf3ade015467a470dd9d619a93808f1` in the
same run as historical tags; it selected `v0.9.5` as the newest v0.9 patch
release. The `v0.9.4` column in [Milestone comparison](#milestone-comparison)
comes from an earlier run, so compare across columns only within one run.

| Item | Value |
| --- | --- |
| Machine / OS | Apple M1, macOS 14.8.3 (23.6.0), arm64 |
| Compiler / flags | Apple Clang 16.0.0 (clang-1600.0.26.6), `-std=c17 -O2 -g -Wall -Wextra` (`make release`, stripped) |
| Make / Git | GNU Make 3.81, Git 2.39.5 (Apple Git-154) |
| Candidate | HEAD `e01509e5ebf3ade015467a470dd9d619a93808f1`, binary 193,096 bytes |
| Method | `python3 benchmarks/history.py --candidate HEAD <json>`, 3 warm-ups + 20 measured rounds alternating forward/reverse, no parallel test suite |

### Candidate results and within-run comparison

All values come from the single run above. P95 is the 19th sorted sample
and IQR uses inclusive quartiles. The candidate adds only CI, test,
documentation and help-path cleanup changes on top of `v0.9.5`, and its
sizes and latencies remain within run-to-run variation of `v0.9.5`; no
regression appeared.

| Measure | v0.9.5 median | Candidate median | Candidate P95 | Candidate IQR | Median change |
| --- | ---: | ---: | ---: | ---: | ---: |
| Binary (bytes) | 193096 | 193096 | — | — | 0 |
| Log startup (ms) | 32.91 | 32.13 | 33.39 | 2.20 | -0.78 |
| Log RSS (MiB) | 2.23 | 2.22 | 2.36 | 0.05 | -0.02 |
| Idle CPU (%) | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| Log `j` (ms) | 0.88 | 0.86 | 0.99 | 0.20 | -0.02 |
| Disable grouping (ms) | 0.78 | 0.78 | 0.83 | 0.04 | 0.00 |
| Local search (ms) | 4.92 | 4.97 | 6.11 | 0.66 | +0.05 |
| End across pages (ms) | 51.38 | 51.48 | 52.39 | 1.63 | +0.10 |
| Graph startup (ms) | 44.90 | 45.16 | 45.80 | 0.81 | +0.26 |
| Graph RSS (MiB) | 2.27 | 2.27 | 2.34 | 0.02 | 0.00 |
| Graph `j` (ms) | 0.32 | 0.32 | 0.34 | 0.01 | 0.00 |
| Status startup (ms) | 15.68 | 15.81 | 16.17 | 0.31 | +0.13 |
| Status RSS (MiB) | 2.20 | 2.20 | 2.25 | 0.23 | 0.00 |
| Unified startup (ms) | 35.34 | 35.54 | 36.33 | 0.58 | +0.20 |
| Unified RSS (MiB) | 2.94 | 2.95 | 3.09 | 0.05 | +0.02 |
| Unified PageUp (ms) | 0.52 | 0.50 | 0.55 | 0.04 | -0.02 |
| Unified startup, syntax off (ms) | 38.64 | 38.77 | 39.55 | 0.75 | +0.14 |
| Unified RSS, syntax off (MiB) | 2.97 | 2.95 | 3.11 | 0.07 | -0.02 |
| Unified PageUp, syntax off (ms) | 0.46 | 0.46 | 0.49 | 0.03 | 0.00 |
| Side-by-side startup (ms) | 38.99 | 39.51 | 41.73 | 1.19 | +0.52 |
| Side-by-side RSS (MiB) | 3.10 | 3.11 | 3.17 | 0.02 | +0.01 |
| Side-by-side PageUp (ms) | 0.69 | 0.69 | 0.73 | 0.03 | 0.00 |
| Inspector startup (ms) | 32.84 | 32.94 | 33.55 | 0.84 | +0.10 |
| Inspector RSS (MiB) | 3.15 | 3.09 | 3.27 | 0.11 | -0.05 |

The equivalent Git first-page query peaked at 5.50 MiB median (P95 5.70,
IQR 0.23).

### SPEC §10 targets

| Target | SPEC §10 | Candidate median | Verdict |
| --- | --- | --- | --- |
| Stripped binary | < 1 MiB | 193,096 bytes (0.184 MiB) | PASS |
| First usable log frame | < 100 ms | 32.13 ms (P95 33.39) | PASS |
| All measured startups | < 100 ms | graph 45.16, status 15.81, unified 35.54, side-by-side 39.51, inspector 32.94 ms | PASS |
| Log viewer RSS, 500 commits | < 10 MiB | 2.22 MiB (P95 2.36) | PASS |
| Typical diff viewer RSS | < 30 MiB | unified 2.95, syntax off 2.95, side-by-side 3.11, inspector 3.09 MiB | PASS |
| Redraw and local navigation | < 16 ms | log `j` 0.86, unified PageUp 0.50, side-by-side PageUp 0.69 ms (all P95 <= 0.99) | PASS |
| Idle CPU | near 0% | 0.00% over 250 ms | PASS |
| Sanitizer findings and leaks | 0 | 0 local ASan/UBSan; 0 in Linux CI with LeakSanitizer | PASS |

### Accepted deviations and limits

No SPEC §10 performance, memory or sanitizer target is unmet on the
measured macOS arm64 platform; every verdict above is PASS. The accepted
deviations and measurement limits are:

- **Benchmarks are macOS arm64 only.** Shared CI runners are unsuitable
  for stable latency/RSS figures, so the maintainer's machine is the
  measurement source; Linux CI covers builds, tests and sanitizers.
- **Active patch retention, not a multi-patch cache.** Only the selected
  file's patch is retained (up to 16 MiB) and it is discarded when
  switching files, rather than keeping a shared 16 MiB cache of several
  patches. This matches on-demand single-file loading and keeps RSS low;
  revisiting a file reloads it.
- **Bounded log window.** The log loads 500 commits per page and retains a
  4-page (2,000-commit) sliding window, evicting the opposite side; search
  covers only retained commits. This matches SPEC §5's bounded-window
  allowance without loading all history.
- **Explicit capture and line bounds.** Git captures are capped at 8 MiB
  (log), 16 MiB (status/diff metadata), 4 MiB (inspection) and 1 MiB
  (untracked preview); stored patch lines are clipped at 64 KiB and a
  patch holds at most 600,000 lines and 10,000 header lines. Over-limit
  inputs show an error or bounded truncated view instead of growing
  memory without limit.
- **Separate RSS samples, no process-tree peak.** Viewer and Git
  subprocess RSS are measured separately; the Git child exits before the
  first frame renders, so a combined process-tree peak is not reported.

### Sanitizers

- Local macOS arm64, `make sanitize` at `e01509e`: ASan/UBSan unit suite
  and `PG_QUICK=1` smoke integration passed with 47 smoke checks, 0
  failures and no sanitizer findings. LeakSanitizer is disabled on macOS
  by the Makefile.
- GitHub Actions Linux `sanitize` job at `e01509e` (GCC,
  ASan/UBSan plus LeakSanitizer with `detect_leaks=1`): passed with no
  leaks or sanitizer findings, confirmed green on the remote run.

Defect audit (2026-12-20, candidate `e01509e`): the GitHub issues query
returned 0 issues or pull requests; README, SPEC, CHANGELOG and benchmark
limitations classify only performance, rendering, compatibility and
future-feature items; no open high-severity memory-safety or
repository-mutation defects were found. Every Git invocation uses
argv-based `posix_spawnp` for read-only commands (`log`, `rev-list`,
`status`, `diff`/`diff-tree`, `ls-files`, `show`, `rev-parse`,
`symbolic-ref`) with `--no-pager`, `GIT_OPTIONAL_LOCKS=0`, prompt and
lazy-fetch disabling; there is no shell execution and no write inside the
inspected repository (preview `fopen` is read-only; clipboard helpers
only receive stdin). Audit verdict: criterion satisfied for `e01509e`.

Reproduce with a new output filename:

```sh
python3 benchmarks/history.py --candidate HEAD /tmp/prettygit-v1.0-rc.json
python3 benchmarks/report.py /tmp/prettygit-v1.0-rc.json
```

## v0.9 Public release

The v0.9 series (v0.9.0 public repository readiness and
`--no-group-by-day`, through v0.9.5 graph/inspector/copy/help polish)
has no separate benchmark run in this document: its `v0.9.4` medians
are the last column of the single v0.1–v0.9.4 run in
[Milestone comparison](#milestone-comparison), and `v0.9.5` is the
baseline column of the [v1.0 release candidate](#v10-release-candidate)
run above. Within that single run, versus v0.8.0:

- Jumping to the oldest commit got faster: 77.22 → 51.95 ms at the
  median (P95 81.44 → 54.23 ms). Since v0.9 the viewer loads the
  remaining history with one Git query when it fits in a single load
  (`166c246`), instead of paging.
- Viewer RSS stayed flat: 2.19 MiB in the log (unchanged), unified
  3.02 → 2.98 MiB, side-by-side 3.17 → 3.12 MiB, inspector
  2.92 → 2.94 MiB. The stripped executable grew by 2,208 bytes, to
  176,200 bytes.
- Median startup rose by roughly 5 ms (log 27.96 → 33.13, unified
  29.70 → 34.90, side-by-side 32.67 → 38.14) and by 13.8 ms in graph
  mode (30.33 → 44.16), while the inspector stayed at about 31.5 ms.
  The v0.9 series added search-match highlighting and a shared branch
  header, and the spread widened (log IQR 1.56 → 3.43 ms), so part of
  the shift is run-to-run variation. All medians remain far below the
  100 ms target.
- Navigation is unchanged: log `j` 0.60 → 0.62 ms, PageUp 0.49 →
  0.48 ms unified and 0.73 → 0.65 ms side-by-side, all below the
  16 ms redraw target.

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

The standard suite used the 80×24 PTY and fixtures described in
[Platform and method](#platform-and-method).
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

## Commit inspector results (v0.4)

`prettygit show HEAD` on the same fixture (after the diff section,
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

## Status view results (v0.2)

| Metric | Measured |
| --- | --- |
| Viewer RSS, 5,000 untracked entries (`ps`, median of 3) | 2.08 MiB |
| Status first frame (spawn to first entry, median of 3) | 43.1 ms |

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

### Limitations of the v0.1–v0.5 measurements

- Viewer and Git RSS are measured separately. A process-tree peak was not
  captured because the Git child exits before the first frame renders;
  summing the two figures is an upper bound, not a measured peak.
- First-frame latency includes pty/process spawn overhead in the harness.
- Measurements are macOS/arm64 only. Linux ncursesw is detected at build
  time but was not benchmarked; do not compare sanitizer builds against
  these release numbers.
