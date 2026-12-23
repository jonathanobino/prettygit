# PrettyGit

[![CI](https://github.com/jonathanobino/prettygit/actions/workflows/ci.yml/badge.svg)](https://github.com/jonathanobino/prettygit/actions/workflows/ci.yml)

**See Git. Don't change it.**

PrettyGit is a lightweight, read-only Git viewer for the terminal. It aims to
make commit history, working tree status and code review easier to navigate,
even in large repositories.

**Status: v1.2.1 — hierarchical file tree fixes.**

## Why PrettyGit?

- A two-line commit log grouped by local day by default, with an optional graph.
- Interactive status view with grouped, collapsible entries.
- Diff view with a file list, unified and side-by-side layouts, and
  language-aware syntax highlighting enabled by default.
- Commit inspection by clicking/Enter in the log or with `show`;
  clicking the hash in the inspector copies the full hash to the clipboard.
- Responsive layouts that adapt to terminal size.
- Bounded memory usage and on-demand loading of Git data.
- No language runtime, background daemon or repository-modifying actions.

PrettyGit complements Git rather than replacing it. Continue using Git for
commits, staging, checkout, fetching, merging and other write operations.

**How did wind alerts reach the city summaries?** Type `/summaries` and press `Enter` to find the commit, then press `Enter`
again to inspect the change.

![PrettyGit searches history and explores wind alert changes across city files](docs/screenshots/prettygit-demo.gif)

Scroll through the patch, use `Tab` to focus the file list, and press `s` to
compare old and new code side by side. Press `Esc` to return to history.

## Quick start

### Prerequisites

- Git, GNU Make, a C17 compiler and the ncurses development headers.
  On macOS 14 or newer, `xcode-select --install` provides the Apple
  Command Line Tools.
  On Linux, install your distribution's ncurses development package.
- `curl` if you use the one-line installer below.
- Python 3 is only needed for the test suite and benchmarks, not for the
  built binary.

CI builds and tests with Clang on macOS, GCC on Ubuntu 24.04 and GCC in
an Arch Linux container; release benchmarks use Apple Clang 16.0.0.
PrettyGit requires Git 2.15 or newer (`status --porcelain=v2` needs Git
2.11 and `GIT_OPTIONAL_LOCKS` support needs Git 2.15) and uses literal
pathspec magic (`:(literal)`). `GIT_NO_LAZY_FETCH` is honored on Git 2.45
or newer; older versions ignore it. It is developed and tested with Git
2.39.5 on macOS and the Git versions packaged by Ubuntu 24.04 and Arch
Linux in CI. GNU Make 3.81 compatibility is maintained.

### Build from source

```sh
git clone https://github.com/jonathanobino/prettygit.git
cd prettygit
make release
./prettygit --version
```

`make` builds `./prettygit` for local development; `make release` builds the
optimized, stripped release binary. See [Development](#development) for
overrides and test targets.

### Install

The one-line installer downloads the latest verified release binary for
macOS arm64 or Linux x86_64 (including Arch), checks its SHA-256 checksum
and installs it at `~/.local/bin/prettygit`; on unsupported platforms it
falls back to cloning `main` and building from source. Run it again to
update.

```sh
curl -fsSL https://raw.githubusercontent.com/jonathanobino/prettygit/main/install.sh | sh
prettygit --version
```

If the installer reports that the install directory is missing from your
`PATH`, follow its instructions before running `prettygit --version`.
For a custom prefix, replace `| sh` with `| sh -s -- --prefix /absolute/path`.

From a local checkout, the same script builds from the current source
tree instead:

```sh
./install.sh                          # ~/.local/bin/prettygit
./install.sh --prefix /absolute/path  # custom prefix
```

Or use Make directly (default prefix `/usr/local`; `DESTDIR` supported):

```sh
make install PREFIX="$HOME/.local"
```

### First run

Run `prettygit` inside any Git repository:

```sh
cd /path/to/repository
prettygit
```

Press `?` for help or `q` to quit. `prettygit log`, `prettygit status`,
`prettygit diff` and `prettygit show HEAD` open the other views directly;
`prettygit --help` and `prettygit --version` print without opening the TUI.
PrettyGit requires an interactive terminal and finds repositories through
normal Git discovery, including from subdirectories.

### Uninstall

Use the same prefix as the installation:

```sh
curl -fsSL https://raw.githubusercontent.com/jonathanobino/prettygit/main/uninstall.sh | sh
```

For a custom prefix, replace `| sh` with `| sh -s -- --prefix /absolute/path`.
From a local checkout, run `./uninstall.sh` or
`./uninstall.sh --prefix /absolute/path` directly. Both scripts honor
`PREFIX` and `DESTDIR`. Uninstalling removes only the installed binary and
leaves your shell profile alone.

### Known limitations

- Git queries run synchronously; loading a further page or refreshing can
  briefly block input on very large/slow repositories.
- In graph mode, connector lines at a freshly loaded page boundary are
  drawn for that page (Git recomputes the graph for the requested window).
- Day grouping is a display-only layer: it never changes commit ordering,
  selection or pagination, and a page loaded mid-date starts with that
  date's header.
- The status model is bounded by a 16 MiB `git status` output cap and
  250,000 grouped entries; diff file metadata shares the same style of
  bound (16 MiB captured output, 250,000 files). Larger outputs fail with
  a visible error instead of growing memory without limit.
- `--watch` (opt-in; there is no `w` key) relies on FSEvents on macOS and
  inotify on Linux, coalesces relevant events for about 500 ms after the
  last event, refreshes only the affected active view (inactive views
  reload when entered), preserves selection/scroll where possible, and
  never polls or fetches. On Linux, exceeding 4096 watches or 2 MiB of
  watched path storage disables watching with a visible warning and
  manual `r` fallback; macOS caps ignore-prefix filtering only and keeps
  watching conservatively. Platforms without notifications use the same
  manual fallback warning.
- With `--watch`, ignored directories without tracked index entries are
  pruned from watching; ignored files directly in watched directories
  still trigger conservative refreshes, and a directory containing
  tracked entries (including submodules) is never pruned. `.gitignore`
  and `.git/info/exclude` changes rebuild the filter (as does a queue
  overflow), and index changes revalidate pruned directories so
  force-added files start being watched; changes to a configured global
  excludes file take effect at the next rebuild or restart. Changes inside a
  submodule's internal Git metadata (such as its checked-out HEAD) are not
  seen as parent ref updates — use `r` or make a worktree change.
- Each loaded patch is capped at 16 MiB (only the active file is loaded;
  previous patches are discarded), and stored line text is capped at
  64 KiB per line (longer lines are truncated, not fatal). Combined merge
  diffs (`diff --cc`) are labelled but not rendered line-by-line.
- Additional hard bounds: log Git output is capped at 8 MiB and commit
  inspection at 4 MiB; captured error text is capped at 64 KiB; a parsed
  page holds at most 5,000 commits and 16,384 rows, and a patch at most
  600,000 lines and 10,000 header lines; untracked previews stop at
  1 MiB/100,000 lines. Highlighting stores at most 256 tokens per line and
  the input queue holds 64 events.
- Grapheme width is approximated (ZWJ sequences, skin tones, flags and
  keycaps count as one glyph); exact rendering of exotic emoji sequences
  still depends on the terminal and system libraries.
- macOS system ncurses 6.0 drops wheel-down mouse reports, so PrettyGit
  parses terminal mouse input itself (rendering still uses ncurses wide
  APIs); both SGR and legacy mouse encodings are supported.
- Linux builds and tests run in CI on Ubuntu 24.04 (GCC) and Arch Linux
  (GCC container), and Linux terminal use is validated. Performance
  benchmarks in this repository were measured only on macOS arm64; shared
  CI runners are unsuitable for stable latency/RSS numbers, so the
  maintainer's macOS machine remains the measurement source.

## Screenshots

Follow the `feat/trail-search` branch in Trailhead, a sample hiking app.
Press `1`, `2` or `3` to switch between views.

### Log · `prettygit log`

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/log-dark.png">
  <img alt="Commit history grouped by day, with the query parser refactor selected and branch and tag labels visible" src="docs/screenshots/log.png">
</picture>

### Status · `prettygit status`

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/status-dark.png">
  <img alt="Working tree with a staged rename, five unstaged changes and three untracked entries" src="docs/screenshots/status.png">
</picture>

### Diff · `prettygit diff`

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/diff-dark.png">
  <img alt="Unified TypeScript diff highlighting the new result limit and changes to search term handling" src="docs/screenshots/diff.png">
</picture>

### Show · `prettygit show`

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/show-dark.png">
  <img alt="Commit inspector for the query parser refactor, with hash, author, subject, message line and a TypeScript diff pane" src="docs/screenshots/show.png">
</picture>

## PrettyGit vs Hunk and Lazygit

Medians from 20 runs per tool on macOS arm64 after three warm-ups.
All three used the same 620-commit repository and 1,000-hunk diff.

| Measure | PrettyGit 1.2.0 | Hunk 0.23.0 | Lazygit 0.68.0 |
| --- | ---: | ---: | ---: |
| Log startup | 32.79 ms | 209.18 ms | 1242.90 ms |
| Log RSS | 2.28 MiB | 113.70 MiB | 26.34 MiB |
| Move one commit | 0.97 ms | 23.02 ms | 3.93 ms |
| Confirm search | 6.31 ms | 19.41 ms | 7.70 ms |
| Unified diff startup | 34.88 ms | 1025.18 ms | 1130.64 ms |
| Split diff startup | 36.09 ms | 1015.61 ms | N/A |
| Show commit subject | 31.27 ms | 1053.54 ms | 1212.28 ms |

Startup measures time to expected content in a pseudo-terminal. RSS covers
only the native viewer. PrettyGit medians come from the v1.2.0 release
candidate measured with the shared protocol (2026-12-23, macOS arm64), where
search includes typing the query and ends on the search status; Hunk and
Lazygit keep their medians from the earlier cross-tool run, timed from
Enter to the match. Lazygit has no built-in side-by-side diff view and no
`show` subcommand; its log view was used for the commit-subject measurement.
[Full results, limitations and raw data](BENCHMARKS.md#v12-hierarchical-file-tree)

## Usage

```sh
prettygit                       # Open the log (all refs, graph off)
prettygit log                   # Same
prettygit log --graph           # Optional commit graph
prettygit log HEAD              # History reachable from HEAD only
prettygit log --all             # History across all refs (the default)
prettygit log --no-merges -n 100
prettygit log --max-count=100    # Same as -n 100 (-n100 also accepted)
prettygit log --first-parent HEAD
prettygit log --group-by-day     # Date headers are on by default (toggle with 'd')
prettygit log --no-group-by-day  # Start without date headers (toggle with 'd')
prettygit log --watch            # Opt-in live refresh from local changes
prettygit --watch                # Same for the default log view
prettygit status                 # Branch/upstream + grouped working tree
prettygit status --watch         # Live-refreshing status view
prettygit diff                   # Unstaged tracked changes
prettygit diff --watch           # Live-refreshing diff view
prettygit diff --staged          # Staged changes (--cached is an alias)
prettygit diff main...HEAD       # Three-dot (merge-base) comparison
prettygit diff main..HEAD        # Two-endpoint range (same as main HEAD)
prettygit diff main HEAD -- src/ # Two-endpoint comparison, one path
prettygit diff --no-highlight    # Diff without syntax highlighting
prettygit diff --untracked       # Unstaged + untracked files as additions
prettygit show HEAD              # Inspect a commit (default revision: HEAD)
prettygit log main..HEAD -- src/
prettygit --help                # Plain help, no TUI
prettygit --version
```

Only the options above are accepted; anything else fails with an explicit
error instead of being passed through to Git. `-h` and `-V` are short
aliases for `--help` and `--version`; `log` also accepts
`--max-count <count>` and `-n<count>`. `status` takes only `--watch`,
`show` takes at most one revision (default `HEAD`) and rejects `--watch`,
`--staged`/`--cached` accepts at most one revision, and `--untracked` is
valid only for the unstaged diff. Revisions, ranges and pathspecs (after
`--`) keep native Git semantics. Exit status is 0 for `--help`/`--version`
and clean quits, 2 for command-line usage errors, and 1 for terminal, Git
or runtime errors.

`--watch` is opt-in and CLI-only (there is no `w` toggle). After a
relevant local filesystem or Git metadata event it waits about 500 ms of
quiet (each relevant event restarts the debounce) and then refreshes only
the affected active view from local state; inactive views are marked dirty
and reload when entered. It never polls or fetches. Ignored directories
that contain no tracked index entries are omitted from watching, while
ignored individual files inside watched directories still trigger a
conservative refresh. Editing `.gitignore` or `.git/info/exclude`, or
overflow of the notification queue, rebuilds the watch filters; index
changes (for example `git add -f` inside an ignored directory) trigger
targeted revalidation that unprunes directories which gained tracked
entries. Changes to a configured global excludes file take effect at the
next rebuild or restart. Linux caps watching at 4096
watches / 2 MiB of path storage and macOS caps ignore-prefix filtering
(disabling filtering only); Linux watch-budget exhaustion falls back to
manual `r` with a visible warning, as do platforms without filesystem
notifications. Changes to a submodule's checked-out HEAD inside its
internal Git metadata are not classified as parent ref changes (worktree
changes in the submodule still refresh; use `r` if needed).

PrettyGit requires stdin and stdout to be terminals (`TERM` unset or `dumb`
is rejected) and must run inside a Git worktree; subdirectories are found
through normal Git discovery. Outside a repository it exits nonzero, and an
empty repository shows an empty state or a visible Git error instead of a
misleading view. History loads 500 commits at a time; scrolling, PageDown
or End load further pages on demand unless `-n` limits the total. At most
4 pages (2,000 commits) are retained as a sliding window: loading beyond
either side evicts pages from the opposite side, and search covers only
the retained/loaded commits.

Log, status and diff show the current branch at the top, even when viewing
other revisions. Press `r` after switching branches. The header disappears
on small terminals to leave room for content.

After you confirm a search with Enter, matches are underlined. Matches in
the current result are also bold. In a patch, each matching line is one
result, even if the text occurs several times on that line.

In the log, Enter or clicking a commit opens the inspector for exactly
that commit (by full object ID); in the inspector, `m` toggles the full
commit message, clicking the hash (or pressing `y`) copies the full hash
to the clipboard, and Esc returns to the previous view with its selection
and scroll position intact. Hash copying uses `pbcopy` on macOS; on Linux
it tries `wl-copy` under Wayland, then `xclip`/`xsel` — if none is
available, the footer reports that the clipboard is unavailable. Merge
commits diff against their first
parent and root commits against the empty tree, both labelled in the
header.

### Keys (log and status views)

| Input | Action |
| --- | --- |
| `j`/`k`, Up/Down | Next / previous commit |
| Mouse wheel / trackpad | Scroll |
| Click | Select the commit under the pointer |
| PageUp/PageDown, `b`/Space | Page up / down |
| Home/End, `G` | First / last commit |
| `/`, `n`/`N`, Esc | Search loaded commits, next/previous match, clear |
| `g` | Toggle graph |
| `d` | Toggle day grouping (Today/Yesterday/Dec 15, 2026 headers, display only) |
| `m` | Open the selected commit's full message (log only; `m` toggles it in the inspector) |
| `r` | Refresh from local Git state (never fetches); with `--watch` the view also refreshes automatically after ~500 ms of quiet |
| `?` | Open the help modal (Esc or `?` closes it) |
| `1` / `2` / `3` | Switch to log / status / diff view |
| `q` | Quit (terminal state is restored) |

The footer highlights shortcut keys in bold. It shows only the shortcuts
that fit, giving search and status messages priority. Press `?` for the
full list in the current view. Use `j`/`k` to scroll help or `b`/Space to page.

In the status view, entries are grouped as Conflicted, Staged, Unstaged and
Untracked (a file with both kinds of changes appears in both groups).
Enter or clicking a group header collapses/expands it; Enter on a staged or
unstaged file opens its diff, on an untracked file opens the
unstaged+untracked diff with that file selected (bounded read-only
preview rendered as an added file), and on a conflicted file an
explanation (conflicts stay read-only). Native `git diff` ignores
untracked files, so PrettyGit does too by default in `prettygit diff`;
`--untracked` opts in for the unstaged view only.

### Keys (diff and inspector views)

| Input | Action |
| --- | --- |
| `Tab` / Shift-Tab | Focus file list / diff pane (footer shows `[Files]`/`[Diff]`; file-list title is bold while focused) |
| `t` | Show or hide the file list |
| `s` | Toggle unified / side-by-side |
| `H` / `h` | Toggle syntax highlighting |
| `+` / `-` | Widen / narrow the file-list pane |
| Click | Select a file, focus a pane, or (inspector header) copy the hash |
| Mouse wheel | Scroll the pane under the pointer |
| `j`/`k`, Up/Down | Previous/next file (file list) or scroll one line (diff pane) |
| PgUp/PgDn, `[`/`]` | Previous/next hunk in the diff pane (crossing into the adjacent file at either end); page up/down in the file list |
| `b`/Space | Page up/down in the focused pane |
| Home/End, `G` | File list: first/last file. Diff pane: top of the first file / bottom of the last file |
| Left/Right | Scroll long lines horizontally in the diff pane |
| Scroll past either end | Move to the adjacent file (top when moving down, bottom when moving up) |
| `m` (inspector) | Toggle the full commit message; navigation keys and wheel scroll it while shown |
| `y` (inspector) | Copy the full hash to the clipboard |
| `/`, `n`/`N`, Esc | Search, next/previous match, cancel/clear search |
| `r` | Refresh from local Git state (never fetches); with `--watch` the view also refreshes automatically after ~500 ms of quiet |
| `1` / `2` / `3` | Switch to log / status / diff view |
| `?` | Help for the current view |
| Esc (inspector) | Return to the previous view |
| `q` | Quit (terminal state is restored) |

In the diff view (`3`): the file list loads first and only the selected
file's patch loads on demand (cancellable; stale results are discarded).
Below 80 columns one pane shows at a time, 80–139 shows sidebar + unified,
and ≥140 shows sidebar + side-by-side, unless overridden with `t`/`s`.
When files span multiple directories, the sidebar groups them by path.
`Root` contains top-level files. Each group shows basenames and keeps
rename origins visible when space permits. Click a group header or move
to it with `j`/`k` and press Enter or `o` to collapse or expand it.
Collapsed groups show total additions and deletions for their text files
when space permits and stay collapsed across refreshes. Search and cross-file navigation
expand the group containing the selected file.

Scrolling past either end of a file's patch moves to the adjacent file;
only the selected file's patch is loaded at a time.
A thin divider separates the sidebar from the patch. In side-by-side
mode both number columns have the same width. A subtle background marks
missing lines, with a dim dot on terminals without custom colors.

In both layouts, PrettyGit pairs deletions and additions by position
within each change block. A stronger tint or underline marks the span
between the common prefix and suffix, even with syntax highlighting off.
Separate edits on one line share a single span. Unpaired lines, pairs
with a line over 4 KiB and blocks over 128 patch rows retain whole-line
styling. Only visible rows are compared.

Left/Right scrolls only lines wider than the viewport. The sidebar
aligns nonzero addition and deletion counts and hides them when the
basename needs the space. Press `?` for the full list of shortcuts.

Search scope is deliberately local and the footer says so: in the log it
covers only the retained/loaded commits (subject, author, hash and ref
decorations), in status only loaded paths, and in diff/inspector only the
loaded file list plus the current file's patch.

The sidebar marks the selected file with `▎`. The active row has a
stronger highlight while the file list has focus. Status letters keep
their semantic colors.

When a pane's content is taller than its viewport, a one-column scrollbar
appears at the pane's right edge (only then is that column reserved);
click the track to page or drag the thumb. When everything fits, no
scrollbar column is reserved.

## Stack

C17, system ncurses (wide-character API, detected at build time with
`ncursesw`/`ncurses5` config or `pkg-config`, falling back to `-lncurses`),
POSIX, Make and the native Git CLI. Initial platforms: macOS and Linux.
Ghostty is a primary terminal test target. CI builds and tests on macOS
(Clang), Ubuntu 24.04 (GCC) and Arch Linux (GCC container); local
development and release benchmarks use macOS 14.8.3 arm64 with Apple
Clang 16.0.0 and Git 2.39.5. See [BENCHMARKS.md](BENCHMARKS.md) for
measured results and accepted deviations.

PrettyGit is strictly read-only: Git is invoked with an argv array (never a
shell), `--no-pager`, optional locks disabled and prompts/lazy-fetch off.
It never writes repository files, the index, refs or config.

## Development

Development additionally requires Python 3 for the integration tests and
benchmarks (the built binary needs only Git and ncurses). The compiler,
Make, Git and ncurses requirements are listed under
[Prerequisites](#prerequisites).

```sh
make            # debug build -> ./prettygit
make test       # unit tests + pty integration tests on temp repositories
make sanitize   # ASan/UBSan unit tests + smoke integration run
make bench      # release build + reproducible benchmarks (see BENCHMARKS.md)
make release    # optimized, stripped build
make run        # build and open the log in the current repository
make install    # PREFIX=/usr/local by default; DESTDIR supported
make clean
```

`CC`, `CFLAGS`, `CPPFLAGS`, `LDFLAGS`, `PREFIX`, `DESTDIR`,
`NCURSES_CFLAGS` and `NCURSES_LIBS` overrides are supported.

See [BENCHMARKS.md](BENCHMARKS.md) for milestone results and reproducible comparisons.

PrettyGit queries the terminal background with OSC 11 at startup and
when you press `r` to refresh. After switching themes, press `r` to update
the palette. If the terminal does not reply, PrettyGit uses `COLORFGBG`
at startup. For a light background, try `COLORFGBG="0;15" prettygit log`.
On terminals with customizable colors, additions and deletions use
soft green and red backgrounds. Hunk headers distinguish the old and
new ranges. The `+` and `-` markers remain visible in monochrome.

Syntax highlighting is lexical (not a full
parse) and covers TypeScript,
TSX, JavaScript, JSX, JSON, HTML, CSS/SCSS, C/C++, Python, shell, YAML and
Markdown, detected by extension or shebang. Multiline tokens are tracked
within a hunk; context omitted by a hunk resets that state. `H`/`h` (or
`--no-highlight`) disables it, keeping the semantic add/delete colors.

See [CONTRIBUTING.md](CONTRIBUTING.md) for contribution and testing steps,
[SECURITY.md](SECURITY.md) for private vulnerability reporting,
[SPEC.md](SPEC.md) for requirements, [ROADMAP.md](ROADMAP.md) for milestones,
and [AGENTS.md](AGENTS.md) for agent rules.

## License

PrettyGit is released under the [MIT License](LICENSE).
Copyright (c) 2026 Jonathan Obino.
