# PrettyGit changelog

These annotated tags identify development milestones. Tags v0.1.0 through
v0.8.0 were assigned retrospectively. Historical binaries may report an
older version, so use the tag and commit to identify a build.

## v1.4.0 — Themes

- Add built-in color themes: System plus Catppuccin Latte/Mocha,
  Solarized Light/Dark and Gruvbox Light/Dark, each defined by a single
  palette table derived from the official palette and applied to
  selection, hashes and decorations, graph lanes, status letters, diff
  additions/deletions and inline emphasis, syntax tokens, hunk headers,
  missing rows, scrollbar and errors.
- Select the theme at startup with `--theme NAME` or the `[general]`
  config keys `theme`, `theme_light` and `theme_dark`; command-line
  selection takes precedence over the config file. A family follows the
  detected light/dark appearance (including live changes, without
  polling), the light/dark keys override their own side and may mix
  families, and a single specific variant pins the theme.
- Degrade gracefully without rewritable palette entries by quantizing
  the palette once at startup to the closest 256-color or 16-color
  ANSI colors, preserving the existing reduced-color fallbacks. System
  keeps its previous behavior and palette output.

## v1.3.0 — Persistent configuration

- Add persistent configuration read once at startup from an INI file at
  `$XDG_CONFIG_HOME/prettygit/config` (or
  `~/.config/prettygit/config`), with `[general]`, `[log]` and `[diff]`
  sections and documented precedence below command-line options.
- Add `--config FILE` / `--config=FILE` to read an exact config file
  instead of the default path; an unreadable explicit file fails
  immediately before the TUI, while malformed content warns in-app.
- Add complementary CLI flags `--no-graph`, `--no-watch` (log, status,
  diff), `--highlight` and `--untracked`.
- In `show`, `--help` now takes precedence over `--watch` rejection and
  revision-count errors in the same invocation (intentional: help wins
  and exits 0).
- Never block on non-regular explicit config files (for example FIFOs)
  and report them as startup errors instead of hanging.

## v1.2.2 — Untracked files in unstaged diffs

- Include untracked, non-ignored files as additions in the unstaged
  `prettygit diff` by default, with `--no-untracked` as the opt-out.
  `--untracked` is removed, and explicit pathspecs now filter untracked
  entries consistently.
- Update CLI/in-app help, docs and tests for the new default.

## v1.2.1 — Hierarchical file tree fixes

- Fix post-release review findings in the v1.2 file tree: sort diff
  metadata unconditionally so a user `diff.orderFile` cannot make the
  tree builder skip files; expand a collapsed `Root` when a search or
  landing selects a nested file; keep nodes collapsed and the
  file-list viewport unchanged across refreshes; keep `o` collapse
  parked on its header when no fallback file remains visible; and
  preserve distinguishing label tails and group counts at narrow
  sidebar widths.
- Document the v1.2.1 candidate measurements in [BENCHMARKS.md](BENCHMARKS.md).

## v1.2.0 — Hierarchical file tree

- Replace the flat per-directory grouping in the diff file list (and
  the inspector diffs reusing it) with a hierarchical file tree:
  shared path prefixes appear once as intermediate nodes, single-child
  chains are compressed into one node, and every directory node
  collapses to its subtree file count and addition/deletion totals.
  Search and selection expand collapsed ancestors, and node labels
  keep their distinguishing final component and group count visible
  at narrow sidebar widths.
- Document the v1.2 candidate measurements in [BENCHMARKS.md](BENCHMARKS.md).

## v1.1.0 — Live refresh

- Add opt-in `--watch` for `log`, `status` and `diff`: local worktree,
  index and ref changes refresh only the affected active view after a
  fixed trailing 500 ms debounce, preserving selection and scroll.
  Backends are FSEvents on macOS and recursive inotify on Linux, with
  ignored directories pruned via Git's own ignore rules (tracked files
  are never excluded). When filesystem notifications are unavailable
  the viewer warns once and keeps working with manual `r` refresh;
  nothing is polled or fetched.
- Document the v1.1 candidate measurements in [BENCHMARKS.md](BENCHMARKS.md).

## v1.0.1 — macOS deployment target fix

- Build the macOS release archive for macOS 14 or newer. The v1.0.0
  archive was built for macOS 26 by the CI runner's default deployment
  target and did not launch on earlier macOS versions.

## v1.0.0 — First stable release

- Publish native release archives for macOS arm64, Linux x86_64 (Ubuntu
  and Arch builds) with SHA256SUMS checksums on GitHub Releases; the
  one-line installer downloads and verifies the release binary,
  falling back to building from source on unsupported platforms.
- Add GitHub Actions CI on pushes and pull requests: unit and PTY
  integration tests on Ubuntu 24.04 (GCC), macOS (Clang) and Arch Linux
  (container), ASan/UBSan checks on Linux, and release-build verification
  on all platforms.
- Document v1.0 memory limits, compiler and Git version support, CLI
  options and known limitations, including accepted SPEC §10 deviations
  and the macOS-only measurement policy.
- Document representative benchmark and sanitizer results for the v1.0
  release candidate in [BENCHMARKS.md](BENCHMARKS.md).
- Audit for the v1.0 release candidate found no known high-severity
  memory-safety or repository-mutation defects in supported workflows
  (see [BENCHMARKS.md](BENCHMARKS.md)).

## v0.9.5 — Graph, inspector dates, copy toast and help modal

- Render the log graph with rounded box-drawing connectors, `●` commit
  markers and per-lane colors from a small palette when the locale is
  UTF-8. Colors follow the logical branch rather than the screen
  column and the primary lane keeps the muted slate look; Git's ASCII
  graph remains the fallback for terminals without a UTF-8 locale.
  Topology, ordering, paging and alignment are unchanged.
- Show the exact local date and time in the commit inspector header
  next to the relative age (for example "2 hours ago · Dec 20, 2026
  14:32").
- Confirm hash copies with a toast: `y` or clicking the hash shows a
  green "Copied <hash>" box in the bottom-right corner for about two
  seconds; any key or click dismisses it, and clipboard errors keep
  the footer message. Terminals without a UTF-8 locale get a
  reverse-video pill instead.
- Show help as a centered modal over the current view instead of a
  full-screen page. The box sizes to the longest help line, scrolls
  with `j/k`, PgUp/PgDn and the in-box scrollbar, and closes with Esc
  or `?`; terminals without a UTF-8 locale get an ASCII box.
- Fix emoji overlays bleeding over the help modal and the copy toast:
  same-frame queued emoji no longer repaint commit subjects from the
  view behind onto the erased overlay cells.

## v0.9.4 — Quiet installer build

- Silence every warning shown while the installer compiles: the
  ncurses flags no longer redefine `_XOPEN_SOURCE`, diff gutter
  formatting is bounded, and the clipboard tool declarations are
  platform-guarded. No behavior change.

## v0.9.3 — Installer preflight

- Add `cc` to the installer preflight so a missing C compiler fails with
  a clear message before any download, instead of a raw make error.

## v0.9.2 — Resize corruption fix

- Fix screen corruption on rapid window resize by blocking SIGWINCH
  during repaint and forcing a full repaint afterwards.

## v0.9.1 — Internal maintenance

- Fix the macOS rebuild failure ("Killed: 9") by recreating the binaries
  before copying.
- Split the controller into per-view modules and generate header
  dependencies with `-MMD -MP`.

## v0.9.0 — Public repository readiness

- Add `--no-group-by-day` to start the log without date headers; grouping
  stays on by default and the `d` toggle is unchanged.
- Add the MIT `LICENSE`, `CONTRIBUTING.md` and `SECURITY.md`, and expand
  the README quick start.
- Make the repository public as a development preview.

## v0.8.0 — UI polish

- Group commits by local day by default. Press `d` to toggle headers.
- Improve emoji rendering, light theme contrast, selection, scrollbars and
  shortcut hints. Show totals for collapsed folders.
- Highlight changes within paired lines. Distinguish hunk ranges, missing
  rows and line numbers in unified and side-by-side diffs.

## v0.7.0 — Internal consolidation

- Reduce repeated work during hunk navigation and make worker cancellation
  atomic. Separate Git queries, layout, rendering and navigation.
- Fix searches that match only patch text and align missing-newline markers.

## v0.6.0 — UI navigation and readability

- Add draggable scrollbars, collapsible diff directories and clearer pane focus.
- Improve path clipping, date headers, selection and inspector shortcuts.

## v0.5.0 — Cross-file navigation

- Navigate continuously between files in the diff pane while loading patches
  on demand. Document supported commands and limits.

## v0.4.0 — Commit inspector

- Open a commit from the log or with `prettygit show`. Inspect its message,
  copy its hash and review changes against the first parent.

## v0.3.0 — Diff browser

- Browse staged, working-tree and revision diffs with a file list, unified
  and side-by-side layouts, syntax highlighting and on-demand patch loading.

## v0.2.0 — Status

- Display branch and upstream information with grouped, searchable staged,
  unstaged, untracked and conflicted entries.

## v0.1.0 — Native log

- Browse a two-line, paginated history with search, an optional graph,
  revision and path filters, and optional day grouping.
