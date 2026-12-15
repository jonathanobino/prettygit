# PrettyGit

**See Git. Don't change it.**

PrettyGit is a lightweight, read-only Git viewer for the terminal. It aims to
make commit history, working tree status and code review easier to navigate,
even in large repositories.

**Status: v0.2 implemented — log and status views.** `diff` and `show` are
planned milestones (see ROADMAP.md) and currently exit with a clear
"not available" error rather than pretending to work.

## Why PrettyGit?

- A clean, two-line commit log, with an optional graph.
- Interactive status view with grouped, collapsible entries; diff views
  with a navigable file tree arrive later. *(diff later)*
- Language-aware syntax highlighting in unified and side-by-side diffs,
  enabled by default. *(later)*
- Commit inspection with mouse, trackpad and keyboard support. *(later)*
- Responsive layouts that adapt to terminal size.
- Bounded memory usage and on-demand loading of Git data.
- No language runtime, background daemon or repository-modifying actions.

PrettyGit complements Git rather than replacing it. Continue using Git for
commits, staging, checkout, fetching, merging and other write operations.

## Usage (v0.2)

```sh
prettygit                       # Open the log (all refs, graph off)
prettygit log                   # Same
prettygit log --graph           # Optional commit graph
prettygit log HEAD              # History reachable from HEAD only
prettygit log --all             # History across all refs (the default)
prettygit log --no-merges -n 100
prettygit log --first-parent HEAD
prettygit log --group-by-day     # Compact local-date headers (also 'd')
prettygit status                 # Branch/upstream + grouped working tree
prettygit log main..HEAD -- src/
prettygit --help                # Plain help, no TUI
prettygit --version
```

Only the options above are accepted; anything else fails with an explicit
error instead of being passed through to Git. Revisions, ranges and
pathspecs (after `--`) keep native Git semantics. History loads 500 commits
at a time; scrolling, PageDown or End load further pages on demand unless
`-n` limits the total. At most 4 pages (2,000 commits) are retained.

Later milestones will add:

```sh
prettygit diff                  # Unstaged tracked changes
prettygit diff --staged         # Staged changes
prettygit show HEAD             # Inspect a commit
```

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
| `d` | Toggle day grouping (local-date headers, display only) |
| `r` | Refresh from local Git state (never fetches) |
| `?` | Help |
| `1` / `2` | Switch to log / status view |
| `q` | Quit (terminal state is restored) |

In the status view, entries are grouped as Conflicted, Staged, Unstaged and
Untracked (a file with both kinds of changes appears in both groups).
Enter or clicking a group header collapses/expands it; Enter on a file
currently explains that the diff view arrives in v0.3.

Search covers only the commits currently loaded (subject, author, hash and
ref decorations); the footer says so. Press `?` in the TUI for the full list.

## Stack

C17, system ncurses (wide-character API, detected at build time with
`ncursesw`/`ncurses5` config or `pkg-config`, falling back to `-lncurses`),
POSIX, Make and the native Git CLI. Initial platforms: macOS and Linux.
Ghostty is a primary terminal test target.

PrettyGit is strictly read-only: Git is invoked with an argv array (never a
shell), `--no-pager`, optional locks disabled and prompts/lazy-fetch off.
It never writes repository files, the index, refs or config.

## Development

Requirements: Clang or GCC, Make, Git, ncurses development headers/libraries,
and Python 3 for the integration tests and benchmarks (test-only; the
built binary needs only Git and ncurses). On macOS the Apple Command Line
Tools provide compiler, Make and ncurses; on Linux, install the ncurses
development package.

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

Measured baseline (macOS arm64, 620-commit fixture): stripped binary
0.083 MiB, log first frame median 60 ms, log viewer RSS median 2.30 MiB,
idle CPU 0%; status view with 5,000 untracked entries: RSS median
2.36 MiB. See [BENCHMARKS.md](BENCHMARKS.md) for method and caveats.

Known limitations:

- Git queries run synchronously; loading a further page or refreshing can
  briefly block input on very large/slow repositories.
- In graph mode, connector lines at a freshly loaded page boundary are
  drawn for that page (Git recomputes the graph for the requested window).
- Day grouping is a display-only layer: it never changes commit ordering,
  selection or pagination, and a page loaded mid-date starts with that
  date's header.
- The status model is bounded by a 16 MiB `git status` output cap and
  250,000 grouped entries; larger outputs fail with a visible error
  instead of growing memory without limit.
- Grapheme width is approximated per code point; exact rendering of complex
  emoji sequences depends on the terminal and system libraries.
- macOS system ncurses 6.0 drops wheel-down mouse reports, so PrettyGit
  parses terminal mouse input itself (rendering still uses ncurses wide
  APIs); both SGR and legacy mouse encodings are supported.

See [SPEC.md](SPEC.md) for requirements, [ROADMAP.md](ROADMAP.md) for
milestones, and [AGENTS.md](AGENTS.md) for contributor/agent rules.

## License

MIT is the proposed license. Add a LICENSE file with the correct copyright
holder before public distribution.
