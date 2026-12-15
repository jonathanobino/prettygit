# PrettyGit

**See Git. Don't change it.**

PrettyGit is a lightweight, read-only Git viewer for the terminal. It aims to
make commit history, working tree status and code review easier to navigate,
even in large repositories.

**Status: v0.4 implemented — log, status, diff and commit inspector.**

## Why PrettyGit?

- A clean, two-line commit log, with an optional graph.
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

## Usage (v0.4)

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
prettygit diff                   # Unstaged tracked changes
prettygit diff --staged          # Staged changes
prettygit diff main...HEAD       # Three-dot (merge-base) comparison
prettygit diff main HEAD -- src/ # Two-endpoint comparison, one path
prettygit diff --no-highlight    # Diff without syntax highlighting
prettygit diff --untracked       # Unstaged + untracked files as additions
prettygit show HEAD              # Inspect a commit (default revision: HEAD)
prettygit log main..HEAD -- src/
prettygit --help                # Plain help, no TUI
prettygit --version
```

Only the options above are accepted; anything else fails with an explicit
error instead of being passed through to Git. Revisions, ranges and
pathspecs (after `--`) keep native Git semantics. History loads 500 commits
at a time; scrolling, PageDown or End load further pages on demand unless
`-n` limits the total. At most 4 pages (2,000 commits) are retained.

In the log, Enter or clicking a commit opens the inspector for exactly
that commit (by full object ID); in the inspector, `m` toggles the full
commit message, clicking the hash (or pressing `y`) copies the full hash
to the clipboard, and Esc returns to the previous view with its selection
and scroll position intact. Merge commits diff against their first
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
| `d` | Toggle day grouping (local-date headers, display only) |
| `r` | Refresh from local Git state (never fetches) |
| `?` | Help |
| `1` / `2` | Switch to log / status view |
| `q` | Quit (terminal state is restored) |

In the status view, entries are grouped as Conflicted, Staged, Unstaged and
Untracked (a file with both kinds of changes appears in both groups).
Enter or clicking a group header collapses/expands it; Enter on a staged or
unstaged file opens its diff, on an untracked file opens the
unstaged+untracked diff with that file selected (bounded read-only
preview rendered as an added file), and on a conflicted file an
explanation (conflicts stay read-only). Native `git diff` ignores
untracked files, so PrettyGit does too by default in `prettygit diff`;
`--untracked` opts in for the unstaged view only.

In the diff view (`3`): the file list loads first and only the selected
file's patch loads on demand (cancellable; stale results are discarded).
`Tab` switches pane focus (the footer shows `[Files]` or `[Diff]` for the
focused pane, and the file-list title is bold while it has focus), `t`
toggles the file list, `s` toggles
unified/side-by-side (below 80 columns one pane shows at a time, 80–139
sidebar + unified, ≥140 sidebar + side-by-side, unless overridden), and
`H` (or `h`) toggles syntax highlighting, and Left/Right arrows scroll
long lines horizontally in the diff pane. Scrolling past either end of a
file's patch moves to the adjacent file (only the selected file's patch is
loaded at a time). In the file list, directory
parts of paths are dimmed with bold basenames, and `+`/`-` resize the
file-list pane.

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
0.149 MiB, log first frame median 95 ms, log viewer RSS median 2.34 MiB,
idle CPU 0%; status with 5,000 untracked entries: RSS median 2.08 MiB;
diff first frame (highlighted / no-highlight): 52 ms / 51 ms medians;
inspector first frame: 56 ms, RSS 1.91 MiB.
See [BENCHMARKS.md](BENCHMARKS.md) for method and caveats.

Added/deleted diff lines also get tinted line backgrounds, chosen from the
terminal theme detected at startup (OSC 11 query, `COLORFGBG` fallback):
pale green/red tints with dark text on light themes, dark tints with light
text on dark themes, bright green/red otherwise; syntax colors are drawn
on top of the tints, and the file-list add/delete counts use the same
tints. Syntax highlighting is lexical (not a full
parse) and covers TypeScript,
TSX, JavaScript, JSX, JSON, HTML, CSS/SCSS, C/C++, Python, shell, YAML and
Markdown, detected by extension or shebang. Multiline tokens are tracked
within a hunk; context omitted by a hunk resets that state. `H`/`h` (or
`--no-highlight`) disables it, keeping the semantic add/delete colors.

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
- Each loaded patch is capped at 16 MiB (only the active file is loaded;
  previous patches are discarded). Combined merge diffs (`diff --cc`) are
  labelled but not rendered line-by-line.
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
