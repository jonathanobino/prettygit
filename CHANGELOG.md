# PrettyGit changelog

These annotated tags identify development milestones. Tags v0.1.0 through
v0.8.0 were assigned retrospectively. Historical binaries may report an
older version, so use the tag and commit to identify a build.

## v0.9.2 — Resize corruption fix

- Fix the screen corruption seen when resizing the window quickly
  (dragging in Ghostty or iTerm): a SIGWINCH landing inside the repaint
  interrupted the terminal update stream with EINTR, desynchronizing
  ncurses' idea of the physical screen. SIGWINCH is now blocked across
  each repaint and delivered right after, so a pending resize repaints
  from a consistent state.
- Force a full screen repaint after every resize (`clearok`), erasing
  rows left over below the new screen height after shrinking; the branch
  header, footer and log rows no longer show stale duplicates.
- Reproduced the corruption with a SIGWINCH storm against the previous
  build and verified the fix with the same test plus the existing
  resize, small-terminal and no-extra-Git-query integration checks.

## v0.9.1 — Internal maintenance

- Fix the macOS rebuild failure "Killed: 9": recreating the root and
  installed binaries before copying keeps their linker signature valid
  when the content changes between incremental builds.
- Split the controller into per-view modules (`app_log.c`, `app_status.c`,
  `app_diff.c`, `app_events.c`) to keep the context of each change small;
  behavior, the `App` state and resource ownership are unchanged.
- Generate real header dependencies with `-MMD -MP` so editing one header
  no longer recompiles every source file.
- No behavior changes and no re-measured benchmarks: the executable logic
  is identical, so published measurements still apply.

## v0.9.0 — Public repository readiness

- Report the version from one definition (`src/version.h`) in `--version`,
  CLI help and in-app help, and refresh milestone references in documentation.
- Add `--no-group-by-day` to start the log without date headers while keeping
  grouping enabled by default and preserving the `d` toggle.
- Scan tracked files and full Git history with Gitleaks 8.30.1; no exposed
  credentials found.
- Isolate clipboard tests from the system clipboard, covering copy by click
  and keyboard plus the unavailable-clipboard message without a desktop.
- Expand the README quick start with prerequisites, build, install, first run,
  uninstall and known limitations; verify it from a fresh clone and align the
  landing page installer text.
- Confirm the PrettyGit/prettygit name and copyright holder, add the MIT
  `LICENSE` (Copyright (c) 2026 Jonathan Obino) and link it from the README.
- Review local paths and historical screenshots before publication: paths
  appear only in superseded v0.7 raw benchmark logs in older commits, current
  benchmarks omit them, and all screenshots show only the synthetic fixture
  with dimension-only image metadata. Retain history unchanged to keep
  milestone tags and recorded commit IDs stable.
- Document contribution and testing workflow in `CONTRIBUTING.md` and private
  vulnerability reporting in `SECURITY.md`; link both from the README.
- Refresh light and dark log, status and diff screenshots in Ghostty from the
  sample repository with the shared branch header, updated footer and unified
  diff layout; use matching 1780×1780 images and align README and landing page
  descriptions and dimensions.
- Add the commit inspector to the landing page gallery and feature cards and to
  the README screenshots, with new light and dark `prettygit show` captures.
- Keep the landing page install copy button at its full label after it resets.
- Lead the landing page benchmarks with hero stats (41× faster log startup than
  Lazygit, 51× less log memory than Hunk, 0.89 ms per commit move), highlight
  the PrettyGit column and drop the jump-to-oldest row from the summary;
  BENCHMARKS.md keeps the measure and explains why it is slower.
- Add an uninstall section with its own copyable command to the landing page
  next to the install steps.
- Make the repository public as a development preview and tag v0.9.0.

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
