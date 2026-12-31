# PrettyGit — Specification

Status: implementation contract, implemented through v1.4 (current release v1.4.0). See ROADMAP.md for delivery order.

## 1. Product and scope

PrettyGit is an interactive terminal Git viewer for large repositories. It unifies log, status, diff and commit inspection in one native executable. Read-only behavior, low resource usage and a minimal responsive UI are first-class requirements.

Non-goals: staging, commits, checkout, fetch/pull/push, merge/rebase, conflict resolution, repository management, AI integration, desktop/web UI, background services, and full Git CLI emulation. No GitHub account or network access is required.

## 2. Platform and build

- C17 with POSIX APIs; Apple Clang and GCC/Clang on Linux.
- System ncurses with wide-character APIs. Detect the appropriate library (`ncurses` or `ncursesw`) at build time or support explicit overrides. Do not assume the same link flags on all systems.
- Makefile compatible with GNU Make 3.81. No mandatory third-party package manager, framework, or runtime beyond Git and ncurses.
- Use locale-aware wide-character rendering (`setlocale`, wide ncurses APIs). Handle emoji and combining characters safely; exact grapheme width may depend on the terminal and system libraries.
- Support common UTF-8 terminals, primarily Ghostty on macOS, and standard Linux terminals. Respect TERM and terminal color capabilities. Restore terminal state on exit, errors and handled interrupts.
- Build targets: `make`, `make run`, `make test`, `make sanitize`, `make bench`, `make release`, `make clean`, `make install`. Support CC, CFLAGS, CPPFLAGS, LDFLAGS, PREFIX and DESTDIR overrides where applicable.

## 3. CLI contract

| Command | Behavior |
| --- | --- |
| `prettygit` / `prettygit log` | History across refs by default, graph off |
| `prettygit log HEAD` | History for an explicit revision; do not implicitly add `--all` |
| `prettygit log --all` | History across refs |
| `prettygit log --graph` | Show commit topology |
| `prettygit log --group-by-day` | Group commits by local calendar day (default) |
| `prettygit log --no-group-by-day` | Start the log without day headers |
| `prettygit log -n 100` | At most 100 commits |
| `prettygit log --no-merges` | Exclude merge commits |
| `prettygit log --first-parent` | Follow first parents |
| `prettygit [log] --watch` | Opt-in live refresh from local changes; no polling or fetch |
| `prettygit [log] --no-watch` | Explicitly disable watch mode (overrides config) |
| `prettygit log --no-graph` | Hide commit topology |
| `prettygit status` | Index and working tree state |
| `prettygit status --watch` | Opt-in live status refresh |
| `prettygit diff` | Unstaged changes + untracked files as additions |
| `prettygit diff --highlight` | Enable syntax highlighting in diffs (default) |
| `prettygit diff --no-untracked` | Unstaged tracked changes only |
| `prettygit diff --untracked` | Include untracked files in the unstaged diff (default) |
| `prettygit diff --watch` | Opt-in live diff refresh |
| `prettygit diff --staged` / `--cached` | Staged changes |
| `prettygit diff main...HEAD` | Native Git three-dot diff semantics |
| `prettygit diff A B` / `A..B` | Native Git two-endpoint diff semantics |
| `prettygit show HEAD` | Inspect the given commit; rejects `--watch` |
| `prettygit [command] --config FILE` / `--config=FILE` | Read exactly FILE instead of the default XDG/HOME config path |
| `prettygit [command] --theme NAME` / `--theme=NAME` | Startup theme for log, status, diff and show: family or pinned variant |
| `prettygit --help` / `--version` | Plain output; no TUI |

`--watch` is CLI-only (no interactive toggle key), off by default, and
available for log, status and diff. Relevant local filesystem/metadata
events are debounced for about 500 ms after the last event before
refreshing the affected active view from local Git state; there is no
polling or fetching. When filesystem notifications are unavailable, the
UI continues in manual mode with a visible warning and `r` still
refreshes. `show --watch` is rejected explicitly.

Startup defaults may also come from a persistent configuration file:
`$XDG_CONFIG_HOME/prettygit/config` when `XDG_CONFIG_HOME` is non-empty
and absolute (following the XDG rules; empty or relative values are
ignored), otherwise `~/.config/prettygit/config`. The format is a
small bounded INI file with sections `[general]` (`watch`, `theme`,
`theme_light`, `theme_dark`), `[log]` (`graph`, `group_by_day`) and
`[diff]` (`highlight`, `untracked`), strict lowercase `true`/`false`
for boolean values, and full-line `#`/`;` comments. Theme values are
strict lowercase names with no aliases: families `system`, `catppuccin`,
`solarized`, `gruvbox`; specific variants `catppuccin-latte`,
`catppuccin-mocha`, `solarized-light`, `solarized-dark`,
`gruvbox-light`, `gruvbox-dark`. (`system-light` and `system-dark` are
not accepted.) A missing file means built-in defaults. Precedence for
every key is command-line options over the config file over built-in
defaults. CLI `--theme` (accepted by log, status, diff and show) replaces
all three theme config keys entirely: a family follows both sides, a
variant pins both sides. Without CLI `--theme`, `theme_light` and
`theme_dark` select their side, accepting a family mapped to that side or
a variant valid for that side (a variant of the wrong side is invalid),
and override `theme` for that side; an unset side falls back to `theme`
(family to that side's variant, variant to itself) and finally to System.
A single variant as `theme` with no side override, or a variant on the
CLI, pins the palette regardless of the detected terminal background;
otherwise the active palette follows the detected light/dark appearance
and switches live on a background change without polling. `system`
preserves the previous behavior. Named themes derive from their official
palettes (Catppuccin Latte/Mocha, Solarized Light/Dark, Gruvbox
Light/Dark medium) plus derived diff tints; the exact palette table is
below. On terminals that cannot rewrite palette entries, named themes
use quantized xterm-256 indices when available, then the closest standard
8/16 colors for the semantic foregrounds (diff tints and selection fall
back to the existing reduced-color behavior); `system` keeps its existing
ANSI/reduced behavior. The file is read exactly once at startup with no
polling or file watching during the session, and is treated as read-only
input: PrettyGit never creates or modifies it, never writes a config file
or `.gitconfig`, and in-app toggles are session-only. Unknown
sections/keys and malformed lines or values produce a warning and are
ignored per key, falling back only for affected keys without crashing;
`--help`, `--version` and subcommand help neither show config warnings
nor depend on the file. `--config FILE` (or `--config=FILE`) is accepted
by every command including the shorthand log invocation and `show`; it
must be non-empty and is opened as an exact path, replacing the XDG/HOME
default entirely (no merge). An unreadable explicit file fails immediately
with a stderr error and nonzero exit before the UI, while malformed or
oversize content still warns in-app and falls back per key; help and
command-line parsing errors take precedence over reading the file.

### 3.1 Theme palettes

Role colors are defined once in a single palette table (`theme.c`) in
RGB 0-1000 units, the ncurses `init_color` scale. `system` keeps the
existing light/dark values unchanged. Named theme foreground/background
roles use official tokens (Catppuccin text/mauve/green/peach/blue/sky/
red/yellow/pink/surface0/overlay1; Solarized base tones and violet/
green/orange/cyan/blue/red/magenta; Gruvbox light/dark medium neutrals
and faded/bright red, green, yellow, blue, purple, aqua, orange). The
six tinted roles (`ADD_BG`, `DEL_BG`, `HUNK_BG`, `MISSING_BG` at 12% and
`INLINE_ADD_BG`/`INLINE_DEL_BG` at 25%) are derived once by mixing the
theme background with its green/red/type/neutral accent and stored as
final values in the same table; no palette mixing runs at render time.
Graph lanes 0..4 use red, green, yellow, blue and the theme's fifth accent
(Catppuccin pink, Solarized magenta, Gruvbox purple). All named roles are
distinct where required and selection foregrounds contrast with their
selection background on the matching side.

| Role | Catppuccin Latte | Catppuccin Mocha | Solarized Light | Solarized Dark | Gruvbox Light | Gruvbox Dark |
| --- | --- | --- | --- | --- | --- | --- |
| `FG_PLAIN` | 298,310,412 | 804,839,957 | 396,482,514 | 514,580,588 | 235,220,212 | 922,859,698 |
| `FG_KEYWORD` | 533,224,937 | 796,651,969 | 424,443,769 | 424,443,769 | 27,400,471 | 514,647,596 |
| `FG_STRING` | 251,627,169 | 651,890,631 | 522,600,0 | 522,600,0 | 475,455,55 | 722,733,149 |
| `FG_NUMBER` | 996,392,43 | 980,702,529 | 796,294,86 | 796,294,86 | 686,227,12 | 996,502,98 |
| `FG_TYPE` | 118,400,961 | 537,706,980 | 165,631,596 | 165,631,596 | 259,482,345 | 557,753,486 |
| `ADD_BG` | 855,907,866 | 182,211,234 | 936,921,783 | 63,221,187 | 923,886,693 | 225,226,156 |
| `DEL_BG` | 923,839,873 | 218,169,237 | 977,873,805 | 104,172,209 | 940,832,689 | 256,172,163 |
| `INLINE_ADD_BG` | 766,866,763 | 251,311,293 | 874,874,668 | 130,277,159 | 857,822,599 | 298,301,155 |
| `INLINE_DEL_BG` | 909,724,777 | 327,225,300 | 960,773,714 | 216,176,205 | 892,709,591 | 364,189,169 |
| `HASH_FG` | 16,647,898 | 537,863,922 | 149,545,824 | 149,545,824 | 27,400,471 | 514,647,596 |
| `SELECT_BG` | 800,816,855 | 192,196,267 | 933,910,835 | 27,212,259 | 835,769,631 | 314,286,271 |
| `SELECT_FG` | 298,310,412 | 804,839,957 | 396,482,514 | 576,631,631 | 235,220,212 | 922,859,698 |
| `SELECT_META` | 549,561,631 | 498,518,612 | 345,431,459 | 345,431,459 | 573,514,455 | 573,514,455 |
| `GRAPH_LOG` | 549,561,631 | 498,518,612 | 345,431,459 | 345,431,459 | 573,514,455 | 573,514,455 |
| `HUNK_BG` | 839,880,961 | 168,189,276 | 893,925,855 | 20,224,258 | 897,889,728 | 205,229,196 |
| `MISSING_BG` | 890,899,921 | 164,166,232 | 914,901,838 | 41,200,242 | 935,893,741 | 207,200,193 |
| `INSERT_FG` | 251,627,169 | 651,890,631 | 522,600,0 | 522,600,0 | 475,455,55 | 722,733,149 |
| `REMOVE_FG` | 824,59,224 | 953,545,659 | 863,196,184 | 863,196,184 | 616,0,24 | 984,286,204 |
| `LANE_0` | 824,59,224 | 953,545,659 | 863,196,184 | 863,196,184 | 616,0,24 | 984,286,204 |
| `LANE_1` | 251,627,169 | 651,890,631 | 522,600,0 | 522,600,0 | 475,455,55 | 722,733,149 |
| `LANE_2` | 875,557,114 | 976,886,686 | 710,537,0 | 710,537,0 | 710,463,78 | 980,741,184 |
| `LANE_3` | 118,400,961 | 537,706,980 | 149,545,824 | 149,545,824 | 27,400,471 | 514,647,596 |
| `LANE_4` | 918,463,796 | 961,761,906 | 827,212,510 | 827,212,510 | 561,247,443 | 827,525,608 |

Support `--` pathspec separation for log and diff. Initially accept only explicitly implemented options and reject unsupported ones with a useful error rather than silently ignoring them. Document supported flags. Never pass arbitrary flags through to Git: options such as output-file, external diff or configuration overrides could defeat read-only behavior or parser assumptions.

Use the current repository/worktree from Git discovery, including invocation from subdirectories. Preserve Git revision/range semantics. No interactive UI when there is no usable terminal: exit cleanly with an explanation (pager mode may define a separate non-interactive fallback). Return nonzero on errors. Empty repositories should have a useful empty state.

## 4. Shared interaction and layout

| Input | Action |
| --- | --- |
| Up/Down, k/j | Navigate or scroll focused pane |
| Mouse wheel / trackpad | Scroll pane under pointer |
| Click | Select/open relevant item, depending on view |
| Enter | Open selected commit or file |
| PageUp/PageDown, b/Space | Page navigation |
| Home/End | First/last item |
| r | Refresh current view from local Git state; no fetch |
| / | Search current view |
| n/N | Next/previous match |
| 1/2/3 | Switch log/status/diff |
| Tab / Shift-Tab | Cycle pane focus |
| g | Toggle graph in log |
| d | Toggle day grouping in log |
| t | Toggle file tree in diff/inspector |
| s | Toggle unified/side-by-side in diff |
| Esc | Back, close overlay or cancel search |
| ? | Context-aware help |
| q | Exit |

Log, status and diff share a single-line header showing the current worktree branch, including unborn branches, or detached HEAD with a short object ID. Refresh it with `r`. Clip long names and hide the header below 6 rows or 12 columns.

Keep the visible selection and scroll position stable across resize and refresh when the item still exists. Do not refresh unrelated views on every action. Use keyboard equivalents for all mouse actions; handle terminal mouse support differences gracefully. The footer highlights keys separately from their descriptions. Show only complete shortcuts that fit after the search prompt, status or loading message. Errors take the full footer row.

After search confirmation, underline visible matches in log, status and diff. Also use bold for matches in the current result (commit, status entry, diff path or patch line). Preserve syntax colors, line backgrounds and inline tints in both diff layouts. On reduced palettes, use bold for inline changes on lines with visible matches so underline remains available for search.

Use terminal-default background, limited semantic colors (add/delete/selection/metadata), and readable monochrome fallbacks. Themes change semantic foreground/background pairs only: search matches stay underline (plus bold for the current match) without recoloring the matched text, and selected status rows keep the existing chip treatment. No mandatory borders or decorative panels. Do not emit untrusted terminal control sequences from repository content. Sanitize control characters before rendering, without altering paths passed to Git.

Responsive defaults (columns): below 80, one pane with a toggleable tree; 80–139, sidebar plus unified diff; 140 or more, sidebar plus side-by-side diff. Respect manual layout overrides when viable; fall back gracefully when space is insufficient. Support very small terminals without crashes or negative dimensions.

## 5. Log

Default: graph off, all refs, newest-first Git history, first 500 commits at most. Fetch further history on demand only when not constrained by an explicit `-n` limit. Do not promise constant memory if retaining all previously loaded pages; use a bounded page window or evict old pages. Graph mode may use native Git graph output with a separate bounded representation that retains connector lines and commit association. When the locale is UTF-8, connectors and markers are rendered as rounded box-drawing glyphs with per-lane colors from a small palette, while Git's ASCII graph stays the fallback for other terminals. Clearly distinguish graph rows from commit rows. Preserve revision ordering and consistent pagination for the selected mode.

Each commit uses exactly two content lines, with an optional blank separator.

Day grouping is enabled by default. Keep `--group-by-day` as an explicit option, support `--no-group-by-day` to start without headers, and toggle grouping with `d`. When navigating back to the first commit of a day, show its header whenever all three rows fit. Render compact, non-selectable date headers whenever the local calendar day changes, using the commit's committer timestamp. Preserve Git ordering, selection, search, pagination and scroll position across toggles and resize. Support grouping with and without graph mode. Include header rows in viewport calculations without introducing additional Git queries or exceeding existing memory budgets.

```text
feat(core): add responsive layout                         cb1c41f3
  Alex · 48 minutes ago · (HEAD -> feature/layout)

fix(ui): handle resize                                    00d6ed05
  Alex · 1 hour ago
```

First line: subject and short hash (right aligned when space allows). Second line: author, relative date and ref decorations. Truncate safely with an ellipsis where needed; prioritize subject readability. Keep the full object ID internally for selection, refresh and inspection. No wrap by default. Highlight the selected commit subtly.

Click or Enter opens the commit inspector. Back restores the log position. Search initially operates on loaded metadata (subject, author, hash, refs), with scope indicated in the UI. Do not imply repository-wide search if it is not implemented.

## 6. Status

Show branch (including detached/unborn HEAD), upstream and ahead/behind counts when available. Group entries as staged, unstaged, untracked and conflicted. A file may appear in multiple groups if index and worktree changes differ. Display adds, modifications, deletions, renames, copies and conflicts accurately; ignored files are excluded by default.

Provide a navigable, collapsible file tree or grouped file list. Selecting a staged entry opens the staged diff for that file; selecting an unstaged entry opens its worktree diff. Untracked files may be previewed as bounded read-only text, clearly labeled as untracked. Binary files show metadata, not raw content. Conflicts show an explicit status and available read-only detail; never resolve them. Refresh must not stage anything or write the index.

## 7. Diff and commit inspector

Use one shared diff engine for unstaged, staged, revision comparisons and commit inspection. File list/tree is populated before loading patch content. Support file selection by click or keyboard, collapsible directories, status markers, change counts when available, and navigation to previous/next file or hunk. Load only selected/requested patches. Continuous navigation across files is desirable, but do not preload every patch to achieve it.

Unified view: old/new line numbers, hunk headers, context, additions and deletions. Side-by-side view: align old/new change blocks with empty placeholders as needed; line pairing is visual, not a semantic code-matching guarantee. Support horizontal scrolling or safe clipping of long lines, configurable wrapping only if implemented correctly, and visible binary/rename/mode-change/no-newline markers.

Commit inspector header: full subject, author, date, hash and refs; clicking the hash copies the full object ID to the clipboard (`y` is the keyboard equivalent); full message accessible separately if long. Show parent(s) and changed files. For merges, compare against first parent by default and label this explicitly; parent selection may be added later. For root commits, compare against the empty tree using Git's root handling, not a hardcoded SHA-1-only tree ID. Use the same diff engine as standalone diff.

### 7.1 Language syntax highlighting (required)

Language-aware syntax highlighting is a core requirement of the diff engine, enabled by default from v0.3 and shared by the commit inspector. Coloring additions and deletions alone is not sufficient.

- Automatically detect language using the file path/extension and, where useful, a bounded content sample. Initial required coverage: TypeScript, TSX, JavaScript, JSX, JSON, HTML, CSS/SCSS, C/C++, Python, shell, YAML and Markdown. Document supported languages and lexical limitations; full semantic parsing is not required.
- Highlight keywords, strings, comments, numbers, and other relevant token classes. Preserve distinct syntax foregrounds and semantic addition/deletion indicators in both unified and side-by-side layouts. Support readable light/dark terminal palettes and reduced-color fallbacks.
- Use lightweight incremental lexical highlighting, not a full AST or repository-wide indexing. Keep lexer state separately for old/new content where necessary. Handle multiline tokens when sufficient context is available; use a bounded context strategy and degrade gracefully when omitted hunk context prevents reliable classification.
- Highlight only the active file on demand, prioritizing visible lines. Bound work per update, token storage, lexer checkpoints and caches; cancel or discard superseded requests. Count highlighting allocations within the existing diff memory budget, not as an additional unbounded cache. Never preload or tokenize every changed file.
- Provide a user-controlled toggle to disable language highlighting; preserve semantic diff colors and line numbers. Unsupported languages fall back to semantic diff coloring without errors.
- Keep C17/system ncurses/Git as the approved stack. No additional libraries, executables or runtimes without approval. If the required coverage or performance cannot be achieved with the approved stack, report the blocker and propose a measured alternative rather than silently dropping the feature.
- Verify representative language fixtures, multiline state, both diff layouts, unknown languages, long lines, terminal safety and bounded resource use. Benchmark highlighting enabled versus disabled; report actual results against section 10. Highlighting must not block input or compromise read-only behavior.

## 8. Architecture

Conceptual module boundaries (adjust only when justified). The current
implementation keeps these responsibilities in flat `src/*.c` files
(`main`, `app`, `event_input`, `git_process`, `*_query`/`*_model`,
`highlight`, `text_util`, `config`) rather than the subdirectories
sketched below. Bounded persistent configuration parsing and path
resolution live in `config.c`. Opt-in live refresh lives in `watch.c`
(repository path discovery, event classification, debounce coalescer,
view-scope masks and Git-backed ignore-directory pruning) with platform
notification backends in `watch_fsevents.c` (macOS), `watch_inotify.c`
(Linux) and `watch_stub.c` (other platforms). On macOS the
CoreServices/FSEvents and (if needed) CoreFoundation frameworks are
loaded on demand via `dlopen` only when `--watch` is enabled and closed
again on teardown, so watch-off runs pay no framework load or RSS cost.

```text
src/
  main.c              # CLI, setup and shutdown
  config.c            # Bounded INI config path resolution and parser
  app.c               # Application state and view navigation
  event.c             # Input, resize and worker notifications
  git/
    process.c         # Safe Git subprocess lifecycle
    repository.c      # Repository discovery
    log.c             # History queries and parsing
    status.c          # Status queries and parsing
    diff.c            # File metadata and patch queries
  model/              # Owned commit, file, hunk and page data
  ui/
    layout.c          # Shared responsive layout
    log_view.c
    status_view.c
    diff_view.c       # Shared with commit inspector
    highlight.c       # Bounded language-aware token styling (module placement may vary)
    file_tree.c
    theme.c
    text.c            # Unicode-safe clipping and sanitization
  util/               # Small reusable allocation/buffer helpers
include/              # Public module interfaces if useful
tests/
benchmarks/
Makefile
```

Keep Git process/parsing code independent of ncurses. Keep rendering free of blocking Git calls. View state and resource ownership must be explicit. Avoid a general-purpose UI framework or speculative abstraction layers.

## 9. Git backend and correctness

- Execute Git with argv-based `posix_spawnp` or `fork`/`exec`; never use `system`, `popen` with assembled shell strings, or shell interpolation. Use explicit supported arguments and validated revisions/pathspec boundaries; protect against option injection.
- Use `git --no-pager`, disable optional locking (`GIT_OPTIONAL_LOCKS=0`) and prevent interactive prompts. Use `--no-ext-diff`, `--no-textconv` and explicit color/format options where applicable. Do not run external helpers for previews. No network-triggering operations; consider partial-clone missing-object behavior and disable lazy fetch where supported. Fail visibly when required data is unavailable locally.
- Read structured machine output: explicit log format with robust field framing, `status --porcelain=v2 -z --branch`, and NUL-delimited name/status or numstat output. Parse rename/copy multi-path records correctly. Do not parse human-oriented status text or assume paths have no spaces, newlines or leading dashes.
- Handle SHA-1 and SHA-256 IDs without fixed full-hash length assumptions. Use full IDs for commit identity. Do not trust ref names, messages, file paths or escape sequences.
- Handle root/merge commits, empty repositories, shallow clones, detached HEAD, worktrees, submodules, missing objects, permission failures and Git subprocess failures. Use explicit empty/error states instead of misleading output.
- Drain stdout/stderr without deadlock; limit captured errors; handle partial reads and interrupted syscalls. Cancel obsolete jobs and reap child processes. If using threads, keep ncurses on the UI thread, use bounded queues, and discard stale results by request ID.
- Do not change repo files, index, refs, config or remote state. No hooks, external diff commands or textconv filters for data retrieval. Test repository integrity before/after representative viewer operations. This is a product behavior contract, not a sandbox against malicious Git installations/configurations.

## 10. Resource budgets and responsiveness

Memory usage must be bounded by explicit limits for retained commit pages, file metadata, patch chunks, caches and worker buffers. Do not load entire repository history, all patches, or giant files into RAM. Use viewport-only rendering, a bounded cache with byte accounting, and incremental reads. If metadata or a patch exceeds budget, show a clear partial/truncated state and offer bounded navigation where supported. Never silently omit data or grow memory without limit.

Initial proposed defaults: 500 commits per initial log page, 16 MiB total patch cache, 64 KiB maximum rendered input line (clip/report larger lines), and a bounded file metadata model. Document actual limits and eviction behavior. Very large single-file patches may use bounded windows with re-read or controlled temporary backing storage outside the repository; do not imply all patches are fully resident.

Use a blocking event loop while idle; no recurring polling or background fetch. Render only on state changes. Slow Git queries must not freeze input once asynchronous loading is introduced. Refresh and navigation cancel superseded work. Do not cache working-tree results across refresh without invalidation. Theme palette resolution, color quantization and pair initialization run only at startup or on a live background side change (never per frame or per poll); rendering uses O(1) cached attribute helpers and fixed pair ids, including for named themes.

Opt-in `--watch` keeps the blocking loop: it adds a pollable notification descriptor plus a debounce deadline, with no recurring polling, timers or fetches when idle or unavailable. Relevant (classified, unfiltered) events coalesce into one refresh about 500 ms after the last event; ignored/filtered events must not reset the timer, and events arriving during a synchronous refresh form a new batch. Only the affected active view reloads (log on HEAD/refs; status on all; diff by comparison mode; commit inspection never auto-reloads); other primary views are marked dirty and reload when entered. Unconfirmed search editing is cancelled before an automatic reload, and selection/scroll state is preserved where the item still exists.

Ignored directories are pruned from watching using Git itself: `git check-ignore` (batched `-z --stdin` where feasible) for directory ignore state, and `git ls-files -z -- <dir>` to veto pruning whenever any tracked index entry (including a submodule entry) exists below the directory. Individual ignored files inside watched directories remain conservative triggers. `.gitignore` in the worktree and `.git/info/exclude` in the actual/common Git directory trigger a bounded full watch-filter rebuild (as does notification queue overflow); index changes trigger targeted revalidation of pruned directories so force-added files become watched; global excludes-file changes take effect at the next rebuild or restart. Drain may perform that bounded, cap-limited Git oracle work on trigger events, never unbounded scans or waiting for future events. Platform notifications may use bounded ignore-prefix filtering (macOS; exceeding caps disables filtering only) or bounded directory watches (Linux: at most 4096 watches and 2 MiB of watched path storage; exceeding after pruning disables watching with a visible warning and manual `r` fallback). Changes to a submodule's internal Git metadata such as its checked-out HEAD are not treated as parent ref updates; worktree changes inside it still refresh.

Initial engineering targets, not guarantees:

| Metric | Target |
| --- | --- |
| Release executable, stripped | < 1 MiB on macOS arm64 |
| Log viewer RSS, 500 commits | < 10 MiB |
| Typical diff viewer RSS | < 30 MiB |
| First usable log frame, warm fixture | < 100 ms |
| Interactive redraw, typical terminal | < 16 ms |
| Idle CPU | Near 0% |
| Sanitizer findings and definite leaks | 0 in exercised paths |

Measure viewer and Git subprocess RSS separately, and process-tree peak memory where possible. Record platform, compiler/build mode, Git version, fixture, terminal size, cache state and measurement method. Do not compare sanitizer memory usage with release targets. Treat targets as hypotheses until measured; report misses and investigate rather than changing budgets silently.

## 11. Testing and distribution

Use small deterministic unit tests for parsers, layout math, bounded buffers and ownership-sensitive code. Use temporary Git repositories for integration tests (never a user's repository). Cover representative normal and edge cases, no mutation, cancellation, and terminal restoration. Use ASan/UBSan for memory-sensitive paths. Add regression tests for confirmed defects, not redundant implementation-detail tests.

Use reproducible synthetic benchmarks from the first milestone: small repo, 500+ commits, large file count, large patch, pathological long line, and repeated navigation/refresh as appropriate to the implemented scope. Use release builds and report actual measurements. Validate terminal behavior in Ghostty and at least one Linux terminal before stable release.

GitHub Actions runs build and test checks on macOS, Ubuntu and Arch Linux, and native release archives with checksums are published from version tags. PrettyGit is released under the MIT License (see LICENSE).

## 12. Native pager integration (under consideration, not currently planned)

Direct commands are the primary interface. An optional pager mode may integrate with `git log`, `git diff` and `git show`, but piped output does not reliably communicate original arguments, selected revision ranges or pathspecs. Do not infer the original query from formatted text. A stream-only pager may display/refresh only what it can faithfully support; repository-aware refresh and navigation require explicit context, e.g. a wrapper or documented direct invocation. `git status` should use the dedicated command or optional alias. Never silently install global Git configuration, intercept machine-readable Git output, or recurse into PrettyGit when invoking Git internally.
