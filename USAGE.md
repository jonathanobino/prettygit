# PrettyGit usage details

This guide collects the detailed behaviour that used to live in
[README.md](README.md), so the README can stay scannable. PrettyGit
complements Git rather than replacing it: continue using Git for
commits, staging, checkout, fetching, merging and other write
operations. Nothing here replaces the in-app help: press `?` in any
view for the shortcuts of the current view. The footer highlights
shortcut keys in bold and shows only the shortcuts that fit, giving
search and status messages priority; in help, `j`/`k` scroll and
`b`/Space page.

## Prerequisites and platforms

- Git 2.15 or newer (`status --porcelain=v2` needs Git 2.11 and
  `GIT_OPTIONAL_LOCKS` support needs Git 2.15), GNU Make (3.81
  compatibility is maintained), a C17 compiler and the ncurses
  development headers. PrettyGit uses literal pathspec magic
  (`:(literal)`); `GIT_NO_LAZY_FETCH` is honored on Git 2.45 or newer,
  and older versions ignore it.
- On macOS 14 or newer, `xcode-select --install` provides the Apple
  Command Line Tools. On Linux, install your distribution's ncurses
  development package.
- `curl` is only needed for the one-line installer. Python 3 is only
  needed for the test suite and benchmarks, not for the built binary.

CI builds and tests with Clang on macOS, GCC on Ubuntu 24.04 and GCC in
an Arch Linux container; release benchmarks use Apple Clang 16.0.0.
PrettyGit is developed and tested with Git 2.39.5 on macOS and the Git
versions packaged by Ubuntu 24.04 and Arch Linux in CI. Local
development and release benchmarks use macOS 14.8.3 arm64 with Apple
Clang 16.0.0 and Git 2.39.5. Ghostty is a primary terminal test target,
and Linux terminal use is validated in CI. Performance benchmarks in
this repository were measured only on macOS arm64; shared CI runners
are unsuitable for stable latency/RSS numbers, so the maintainer's
macOS machine remains the measurement source.

The system ncurses wide-character API is detected at build time with
`ncursesw`/`ncurses5` config or `pkg-config`, falling back to
`-lncurses`.

PrettyGit is strictly read-only: Git is invoked with an argv array
(never a shell), `--no-pager`, optional locks disabled and
prompts/lazy-fetch off. It never writes repository files, the index,
refs or config, including its own configuration file (read only at
startup; in-app toggles are never saved).

## Command-line options

Only the options listed in the README are accepted; anything else
fails with an explicit error instead of being passed through to Git.
`-h` and `-V` are short aliases for `--help` and `--version`; `log`
also accepts `--max-count <count>`, `-n<count>`, `--no-graph` and
`--no-watch`. `status` accepts `--watch`/`--no-watch`, `diff` accepts
`--highlight`/`--no-highlight`, `--untracked`/`--no-untracked` and
`--no-watch`, and `show` takes at most one revision (default `HEAD`)
and rejects `--watch` (a config-file `watch` is ignored for `show`).
All commands accept `--config FILE`/`--config=FILE` to replace the
default config path and `--theme NAME`/`--theme=NAME` (log, status, diff
and show) to select the startup theme. `--staged`/`--cached` accepts at
most one revision,
and `--untracked`/`--no-untracked` are valid only for the unstaged diff.
Revisions, ranges and pathspecs (after `--`) keep native Git
semantics. Exit status is 0 for `--help`/`--version` and clean quits,
2 for command-line usage errors, and 1 for terminal, Git or runtime
errors.

PrettyGit requires stdin and stdout to be terminals (`TERM` unset or
`dumb` is rejected) and must run inside a Git worktree, found through
normal Git discovery including from subdirectories. Outside a
repository it exits nonzero, and an empty repository shows an empty
state or a visible Git error instead of a misleading view.

Log, status and diff show the current branch at the top, even when
viewing other revisions; press `r` after switching branches. The
header disappears on small terminals to leave room for content.

## Configuration

Startup defaults can come from a small INI file, read once at startup
(no polling or file watching during the session):

- `--config FILE` and `--config=FILE` are accepted by every command
  (including shorthand `prettygit --config FILE` and `show`); the value
  must be non-empty and is opened as an exact path (no `~` expansion).
  The explicit file replaces the XDG/HOME default entirely (no merge).
  An unreadable explicit file (missing, directory, read error) is an
  immediate startup error on stderr with a nonzero exit before the TUI;
  malformed content or an oversize (`>64 KiB`) file still starts the
  session with an in-app warning and fallback for affected keys. Help and
  command-line parse errors take precedence over reading the file.
- Without `--config`, the path is
  `$XDG_CONFIG_HOME/prettygit/config` when `XDG_CONFIG_HOME` is set to
  a non-empty absolute path; otherwise `~/.config/prettygit/config`.
- A missing default file means built-in defaults. PrettyGit never creates
  or modifies the config file and never touches `.gitconfig`.
- Precedence for every key: command-line options override the config
  file (explicit or default), which overrides built-in defaults.
- Format: sections `[general]`, `[log]` and `[diff]`; `key = value`
  lines with spaces/tabs around names and values trimmed; full-line
  comments start with `#` or `;`; blank lines are ignored; a UTF-8 BOM
  and CRLF line endings are accepted.
- Boolean values are strictly lowercase `true` or `false`. Theme values
  are strict lowercase names: families `system`, `catppuccin`, `solarized`,
  `gruvbox` or variants `catppuccin-latte`, `catppuccin-mocha`,
  `solarized-light`, `solarized-dark`, `gruvbox-light`, `gruvbox-dark`
  (`system-light`/`system-dark` are rejected).
- Unknown sections or keys and malformed lines/values produce a
  warning (shown in the footer at startup) and are ignored; malformed
  values never override an earlier valid value, and fall back to
  defaults only for the affected keys. The file is capped at 64 KiB;
  a larger file is rejected with a warning and no values are applied.
- `--help`, `--version` and subcommand help never show warnings and are
  not affected by the config file.
- In-app toggles (`g`, `d`, `H`, `h`, etc.) only change the current
  session and are never written back.

Example `~/.config/prettygit/config`:

```ini
[general]
watch = false
theme = system
theme_light = catppuccin-latte
theme_dark = catppuccin-mocha

[log]
graph = false
group_by_day = true

[diff]
highlight = true
untracked = true
```

| Section | Key | Default | Command-line override | Effect |
| --- | --- | --- | --- | --- |
| `general` | `watch` | `false` | `--watch` / `--no-watch` | Live refresh for log, status and diff (`show` ignores it) |
| `general` | `theme` | `system` | `--theme NAME` | Theme family (follows light/dark) or variant (pins it) |
| `general` | `theme_light` | unset | `--theme NAME` | Light-side variant/family; overrides `theme` for that side |
| `general` | `theme_dark` | unset | `--theme NAME` | Dark-side variant/family; overrides `theme` for that side |
| `log` | `graph` | `false` | `--graph` / `--no-graph` | Show commit topology |
| `log` | `group_by_day` | `true` | `--group-by-day` / `--no-group-by-day` | Local-date headers |
| `diff` | `highlight` | `true` | `--highlight` / `--no-highlight` | Syntax highlighting in diffs and the inspector |
| `diff` | `untracked` | `true` | `--untracked` / `--no-untracked` | Include untracked files in the unstaged diff |

## Watch

`--watch` is opt-in and CLI-only (there is no `w` toggle). It relies on
FSEvents on macOS and inotify on Linux, and coalesces relevant events
for about 500 ms after the last event (each relevant event restarts the
debounce). It refreshes only the affected active view from local state;
inactive views are marked dirty and reload when entered. Selection and
scroll position are preserved where possible. It never polls or fetches.
`--no-watch` explicitly disables a config-file `watch = true`.

Ignored directories without tracked index entries are pruned from
watching; ignored files directly in watched directories still trigger
conservative refreshes, and a directory containing tracked entries
(including submodules) is never pruned. Changes to `.gitignore` and
`.git/info/exclude` rebuild the watch filters (as does a notification
queue overflow), and index changes revalidate pruned directories so
force-added files start being watched. Changes to a configured global
excludes file take effect at the next rebuild or restart.

On Linux, exceeding 4096 watches or 2 MiB of watched path storage
disables watching with a visible warning and manual `r` fallback;
macOS caps ignore-prefix filtering only (disabling filtering only) and
keeps watching conservatively. Platforms without filesystem
notifications use the same manual fallback warning.

Changes inside a submodule's internal Git metadata (such as its
checked-out HEAD) are not seen as parent ref updates — use `r` or make
a worktree change. Worktree changes inside the submodule still refresh
the parent views.

## Limits and bounds

All captured data is bounded; larger outputs fail with a visible error
instead of growing memory without limit.

| Area | Bound |
| --- | --- |
| `git status` output model | 16 MiB captured output, 250,000 grouped entries |
| Diff file metadata | 16 MiB captured output, 250,000 files |
| Each loaded patch | 16 MiB (only the active file is loaded; previous patches are discarded) |
| Stored line text | 64 KiB per line (longer lines are truncated, not fatal) |
| Log Git output | 8 MiB |
| Commit inspection output | 4 MiB |
| Captured error text | 64 KiB |
| Parsed log page | 5,000 commits and 16,384 rows |
| Patch | 600,000 lines and 10,000 header lines |
| Untracked previews | 1 MiB / 100,000 lines |
| Syntax highlighting | 256 tokens per line |
| Input queue | 64 events |

Combined merge diffs (`diff --cc`) are labelled but not rendered
line-by-line.

## Loading and pagination

History loads 500 commits at a time; scrolling, PageDown or End load
further pages on demand unless `-n` limits the total. At most 4 pages
(2,000 commits) are retained as a sliding window: loading beyond either
side evicts pages from the opposite side, and search covers only the
retained/loaded commits.

Day grouping is a display-only layer: it never changes commit ordering,
selection or pagination, and a page loaded mid-date starts with that
date's header.

## Search scope

Search scope is deliberately local, and the footer says so: in the log
it covers only the retained/loaded commits (subject, author, hash and
ref decorations), in status only loaded paths, and in diff/inspector
only the loaded file list plus the current file's patch.

After you confirm a search with Enter, matches are underlined. Matches
in the current result are also bold. In a patch, each matching line is
one result, even if the text occurs several times on that line.

## Status view

In status, entries are grouped as Conflicted, Staged, Unstaged and
Untracked (a file with both kinds of changes appears in both groups).
Enter or clicking a group header collapses/expands it; Enter on a
staged or unstaged file opens its diff, on an untracked file opens the
unstaged+untracked diff with that file selected (bounded read-only
preview rendered as an added file), and on a conflicted file an
explanation (conflicts stay read-only). Native `git diff` ignores
untracked files, so PrettyGit lists them as additions by default in
the unstaged `prettygit diff`; `--no-untracked` excludes them from
the unstaged view.

## Diff and inspector

In the log, Enter or clicking a commit opens the inspector for exactly
that commit (by full object ID), and Esc returns to the previous view
with its selection and scroll position intact. In the inspector, `m`
toggles the full commit message, and clicking the hash (or pressing
`y`) copies the full hash to the clipboard: `pbcopy` on macOS, and
`wl-copy` under Wayland then `xclip`/`xsel` on Linux — if none is
available, the footer reports that the clipboard is unavailable. Merge
commits diff against their first parent and root commits against the
empty tree, both labelled in the header.

In the diff view (`3`), the file list loads first and only the selected
file's patch loads on demand (cancellable; stale results are
discarded). Below 80 columns one pane shows at a time, 80–139 shows
sidebar + unified, and ≥140 shows sidebar + side-by-side, unless
overridden with `t`/`s`.

When files span multiple directories, the sidebar groups them by path.
`Root` contains top-level files. Each group shows basenames and keeps
rename origins visible when space permits. Click a group header or move
to it with `j`/`k` and press Enter or `o` to collapse or expand it.
Collapsed groups show total additions and deletions for their text
files when space permits and stay collapsed across refreshes. Search
and cross-file navigation expand the group containing the selected
file. The sidebar marks the selected file with `▎`; the active row has
a stronger highlight while the file list has focus. Status letters
keep their semantic colors. The sidebar aligns nonzero addition and
deletion counts and hides them when the basename needs the space.

Scrolling past either end of a file's patch moves to the adjacent file;
only the selected file's patch is loaded at a time. A thin divider
separates the sidebar from the patch. In side-by-side mode both number
columns have the same width. A subtle background marks missing lines,
with a dim dot on terminals without custom colors.

In both layouts, PrettyGit pairs deletions and additions by position
within each change block. A stronger tint or underline marks the span
between the common prefix and suffix, even with syntax highlighting
off. Separate edits on one line share a single span. Unpaired lines,
pairs with a line over 4 KiB and blocks over 128 patch rows retain
whole-line styling. Only visible rows are compared. Left/Right scrolls
only lines wider than the viewport.

When a pane's content is taller than its viewport, a one-column
scrollbar appears at the pane's right edge (only then is that column
reserved); click the track to page or drag the thumb. When everything
fits, no scrollbar column is reserved.

## Themes and highlighting

Built-in themes are `system` plus the light/dark pairs `catppuccin`
(Latte/Mocha), `solarized` (Light/Dark) and `gruvbox` (Light/Dark,
medium). Select one with `--theme NAME` or `[general] theme`/`theme_light`/
`theme_dark`; see [README.md](README.md#themes) for the exact names and
precedence. A family follows the terminal background; a specific variant
pins it. `theme_light`/`theme_dark` override their side and may mix
families. CLI `--theme` replaces all theme config keys.

PrettyGit queries the terminal background with OSC 11 at startup and
when you press `r` to refresh. If the terminal does not reply, PrettyGit
uses `COLORFGBG` at startup. For a light background, try
`COLORFGBG="0;15" prettygit log`. Following families switch live when the
background reply changes; pinned variants ignore background changes.
`system` preserves the previous behavior and ANSI fallback. Named themes
apply their palette consistently to selection, hashes/decorations,
graph lanes, status letters, diff additions/deletions, inline emphasis,
syntax tokens, hunk headers, missing rows, scrollbar and errors.
On terminals that cannot rewrite palette entries, named themes quantize
to xterm-256 indices when available, then to the closest standard 8/16
colors for semantic foregrounds (diff tints and selection fall back to
the existing reduced-color behavior). Search matches remain underline
(bold for the current match) rather than recolor. On terminals with
customizable colors, additions and deletions use soft green and red
backgrounds. Hunk headers distinguish the old and new ranges. The `+`
and `-` markers remain visible in monochrome.

Syntax highlighting is lexical (not a full parse) and covers
TypeScript, TSX, JavaScript, JSX, JSON, HTML, CSS/SCSS, C/C++, Python,
shell, YAML and Markdown, detected by extension or shebang. Multiline
tokens are tracked within a hunk; context omitted by a hunk resets that
state. `H`/`h` (or `--no-highlight`) disables it, keeping the semantic
add/delete colors.

## Known limitations

- Git queries run synchronously; loading a further page or refreshing
  can briefly block input on very large/slow repositories.
- In graph mode, connector lines at a freshly loaded page boundary are
  drawn for that page (Git recomputes the graph for the requested
  window). Day grouping is display-only; see
  [Loading and pagination](#loading-and-pagination).
- Memory is bounded by fixed caps, and combined merge diffs
  (`diff --cc`) are labelled but not rendered line-by-line; see
  [Limits and bounds](#limits-and-bounds).
- Grapheme width is approximated (ZWJ sequences, skin tones, flags and
  keycaps count as one glyph); exact rendering of exotic emoji
  sequences still depends on the terminal and system libraries.
- macOS system ncurses 6.0 drops wheel-down mouse reports, so
  PrettyGit parses terminal mouse input itself (rendering still uses
  ncurses wide APIs); both SGR and legacy mouse encodings are
  supported.
- Performance benchmarks were measured only on macOS arm64, because
  shared CI runners are unsuitable for stable latency/RSS numbers; see
  [Prerequisites and platforms](#prerequisites-and-platforms). With
  `--watch`, changes inside a submodule's internal Git metadata are
  not seen as parent ref updates; see [Watch](#watch).
