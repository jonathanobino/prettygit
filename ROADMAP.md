# PrettyGit — Roadmap

Each milestone is independently usable and verified. Do not implement later milestones until requested. Acceptance criteria are requirements, not completed work. See SPEC.md for detailed behavior and proposed budgets.

### Closing a milestone

1. Run the functional tests and sanitizer checks on the candidate commit.
2. Compare its release build with the previous tags using the [shared benchmark protocol](BENCHMARKS.md#shared-protocol). For v0.9, append `--candidate HEAD` to the history command. Review the medians, P95 and spread, investigate regressions and report any missed targets.
3. Record the results, update this roadmap and [CHANGELOG.md](CHANGELOG.md), then commit the documentation. Remeasure affected scenarios if the executable changes.
4. Create an annotated `vMAJOR.MINOR.PATCH` tag on the closing commit. Keep existing tags immutable.

## v0.1 — Native log MVP

Deliver a small executable using C17, ncurses, Make and Git CLI. Reproduce the validated Zsh log UX, with two lines per commit and optional day grouping. Establish resource measurements before adding more views.

Acceptance criteria:
- [x] Builds on macOS with existing Apple Command Line Tools and system ncurses; build flags support Linux ncursesw. No additional application dependencies.
- [x] `prettygit` and `prettygit log` open a two-line history view; graph is off by default. Default history includes all refs, explicit revisions restrict scope.
- [x] Support `--graph`, `--all`, `-n`, `--no-merges`, `--first-parent`, and documented revision/pathspec handling. Graph mode preserves real connector lines. Unsupported options fail explicitly.
- [x] Keyboard and mouse/trackpad scrolling work; resize, selection, clipping and small terminals are handled without display corruption. Verify in Ghostty.
- [x] `r` refreshes local history; `q` exits and restores terminal state. Empty/unborn repositories and errors have clear states.
- [x] Load at most the initial 500 commits by default; implement explicit bounded paging for additional history and loaded-metadata search, respecting `-n`.
- [x] Unit/integration tests cover framing, unusual text, revision scope, subprocess failures and read-only behavior. ASan/UBSan checks pass for exercised paths.
- [x] Publish baseline release-binary size, RSS, startup and idle CPU measurements on a reproducible fixture. Record any target misses.
- [x] Optional day grouping via `--group-by-day`
  and the `d` key. Render compact local-date headers
  without changing commit ordering, selection,
  pagination or memory budgets.

## v0.2 — Status

Deliver the second read-only view, reusing shared rendering and event handling.

Acceptance criteria:
- [x] `prettygit status` displays branch/upstream and staged, unstaged, untracked and conflicted entries, including files in multiple groups.
- [x] Parse porcelain v2 NUL output accurately, including rename records and unusual filenames.
- [x] Grouped file tree/list, mouse and keyboard navigation, search, responsive layout and manual refresh work.
- [x] Handle clean, detached and unborn repositories; no staging, index writes or fetching.
- [x] Add focused status parser and integration tests; measure large file-list memory use and report limits.
- [x] Status-to-diff navigation is deferred until the shared diff engine is available; do not expose a broken action.

## v0.3 — Diff engine and file browser

Deliver the main alternative to Hunk.

Acceptance criteria:
- [x] `prettygit diff`, `diff --staged`, `diff --cached`, revision comparisons and pathspecs produce the corresponding native Git diff scope.
- [x] File tree loads independently of patches; selection loads the requested file only. File/hunk navigation works with keyboard and mouse.
- [x] Unified and side-by-side views show correct line numbers, hunks and semantic addition/deletion styles; layout responds to resize.
- [x] Language syntax highlighting is enabled by default in both diff layouts, with automatic detection and required initial language coverage defined in SPEC.md §7.1. Syntax colors remain distinguishable from addition/deletion styles.
- [x] Highlighting is incremental, active-file-only and bounded; multiline context is handled where available. Light/dark palettes, a disable toggle and unsupported-language fallback work.
- [x] Focused highlighting tests and release benchmarks with highlighting on/off verify correctness, responsiveness and existing memory budgets. Missing required coverage is a milestone blocker, not an optional omission.
- [x] Handle binary, rename, delete, mode-change, no-newline and long-line cases without terminal corruption.
- [x] Slow requests are cancellable, stale results are discarded, children are reaped and the UI remains responsive. No busy loop in idle.
- [x] Patch caches, model and input buffers have enforced limits with explicit truncated/partial states. Large patch stress tests and repeated navigation do not cause unbounded memory growth.
- [x] Status entries open the correct staged/unstaged file diff or bounded read-only untracked preview; conflicts remain read-only.
- [x] Tests cover parsing, line alignment, path safety, cancellation and budget enforcement; benchmark large changesets and record results.

## v0.4 — Commit inspector and unified navigation

Acceptance criteria:
- [x] Click/Enter in log opens the exact commit via full object ID; `prettygit show <revision>` opens the same inspector.
- [x] Show metadata, full message access and changed files. Reuse the existing diff engine and file tree.
- [x] Root commits and first-parent merge diffs are correct and clearly labeled.
- [x] Esc restores previous selection and scroll position; log/status/diff shortcuts switch views without unnecessary reloads.
- [x] Search, refresh and responsive layouts are consistent across implemented views.
- [x] Clicking the commit hash in the inspector copies the full hash to the clipboard (with `y` as the keyboard equivalent).
- [x] Add focused integration tests for transitions, merge/root commits, stale results and resource cleanup. Compare resource measurements against earlier milestones.

## v0.5 — Polish and optional Git integration

Acceptance criteria:
- [x] Improve continuous cross-file navigation without preloading all patches.
- [x] Refine syntax highlighting coverage and theme readability where justified by feedback and measurements; retain v0.3 highlighting and resource guarantees.
- [x] Document direct command usage and exact supported options.
- [x] No changes to global Git config without explicit user action; no interference with piped/machine-readable Git commands.
- [x] Verify keyboard/mouse parity, theme fallback, terminal restoration and responsive layouts. Fix measured bottlenecks before adding cosmetic features.

## v0.6 — UI navigation and readability polish

Acceptance criteria:
- [x] Add a normal one-terminal-column scrollbar to scrollable views/panes (log, status, diff file list and patch, inspector message, help) only when the pane's content exceeds its viewport; reserve the rightmost column only while the scrollbar is visible, deriving thumb size/position from totals already computed for scrolling (no extra Git queries, polling, or unbounded scans). Include a proportional thumb, track paging and thumb dragging where the terminal reports it; degrade gracefully on very narrow terminals.
- [x] Distinguish focused from unfocused pane selection in diff/inspector, and keep status letters readable/semantic on selected rows.
- [x] Correct inspector/message-mode footer hints (`m`, `y`, Esc and message scrolling) and make help section headings visually distinct.
- [x] Add a subtle side-by-side center separator in the diff pane.
- [x] Prioritize the target path/basename for long paths and renames in status and the diff file list so truncation does not hide the new path; at narrow sidebar widths, drop per-row +/- counts before truncating basenames.
- [x] Add collapsible directory grouping in the diff file list while preserving selection, search, refresh and keyboard/mouse parity.
- [x] Polish the log view UI: day-grouping header prominence and a readable hardcoded date format (e.g. Dec 15, 2026) independent of locale, graph gutter noise on linear history, selected-row/hash contrast, decoration emphasis, and footer balance between transient status messages and persistent hints, across graph/day-grouped/narrow modes.
- [x] Verify responsive layouts, keyboard/mouse parity, light/dark themes, terminal restoration and affected [benchmarks](BENCHMARKS.md#v07-internal-consolidation); no repository mutation.

## v0.7 — Internal consolidation

Acceptance criteria:
- [x] Use C17 atomics for worker cancellation.
- [x] Share Git argument construction, revision validation and error formatting.
- [x] Report allocation failures when rebuilding status and diff rows.
- [x] Share side-by-side layout calculations across navigation, search and rendering.
- [x] Avoid repeated hunk scans and unnecessary offscreen highlighting.
- [x] Extract scrollbar and theme code.
- [x] Isolate patch worker ownership and cleanup.
- [x] Separate view rendering from navigation.
- [x] Run regression and sanitizer checks and record comparable before/after release benchmarks in [BENCHMARKS.md](BENCHMARKS.md#v07-internal-consolidation).

On the 1,000-hunk fixture, median
PageUp latency near the end of the patch fell from 22.29 ms to 1.66 ms.
Idle log RSS rose from 2.17 to 2.22 MiB. These are single runs of each
benchmark, with seven samples for both metrics.

## v0.8 — UI polish

Acceptance criteria:
- [x] Keep the log free of permanent panels, borders and per-commit separators. Improve author and date contrast, mute unselected hashes and mark the selected commit with `▎`. Allow one column of padding on each side when space permits. Group by day by default and restore the header when navigating back to the first commit of a day. Emphasize day headers with Today, Yesterday or the weekday and prioritize the full date on narrow screens.
- [x] Style footer keys separately from their descriptions. Give search and transient messages priority on narrow screens and show only complete shortcuts.
- [x] Increase scrollbar thumb contrast against a subtle track. Keep the thumb at least one cell tall and leave a column between hashes and the scrollbar when space permits. Preserve track paging and dragging.
- [x] Simplify the diff sidebar. Label the repository root `Root`, omit directory prefixes already shown by the group, keep renames clear, align addition and deletion counts and hide zero counts. Show group totals on collapsed directories.
- [x] Replace the selected file's underline with the log's `▎` marker and background highlight. Keep pane focus distinct and status letters readable.
- [x] Soften addition and deletion backgrounds in unified and side-by-side diffs. Preserve syntax contrast and distinct `+` and `-` markers across light, dark and reduced-color themes.
- [x] Add bounded intra-line change emphasis for paired add/delete lines, with a safe fallback for pathological lines/blocks and no unbounded work or memory.
- [x] Give hunk headers a subtle background. Highlight `@@`, distinguish old and new ranges and keep the function name readable.
- [x] Mute unchanged line numbers, retain semantic colors for changed lines and align both side-by-side number columns to the same width. Leave one space between change markers and code when space permits.
- [x] Use a subtle background for missing rows in side-by-side diffs so they remain distinct from actual blank lines.
- [x] Add a subtle vertical separator between the visible file sidebar and the patch, consistent with the side-by-side divider.
- [x] Document toggles in help. Test the two-line log and unified and side-by-side diffs with keyboard and mouse, resize, search and paging. Cover long paths, long refs and Unicode subjects including ✨ and ✅. Check light, dark and reduced-color terminals.
- [x] Compare [release redraw latency and memory use](BENCHMARKS.md#v08-ui-polish) before and after the changes. Keep rendering viewport-only and avoid extra Git queries during redraw.

## v0.9 — Public repository readiness

Acceptance criteria:
- [x] Confirm project and executable name availability and the copyright holder. Add the MIT license in `LICENSE` and link it from the README.
- [x] Scan tracked files and the full Git history with Gitleaks. Review findings and resolve any exposed credentials before publication.
- [ ] Review commit email addresses, local paths in historical benchmarks and current and past screenshots for personal or private information. Decide what to retain before making the history public.
- [x] Use a single version definition for `--version` and in-app help. Update tests and documentation to reflect the current development milestone.
- [x] Add `--no-group-by-day` to start the log without date headers. Keep grouping enabled by default and preserve the `d` toggle. Document and test both startup modes.
- [x] Show the current branch in a shared single-line header across log, status and diff. Handle detached and unborn HEAD, shorten long names and reclaim the row on small terminals.
- [x] Highlight search matches in log, status and diff. Distinguish the current match in light, dark and reduced-color themes while preserving syntax highlighting and diff line tints.
- [x] Isolate clipboard tests from the system clipboard. Verify copying by click and keyboard and the unavailable-clipboard message without a desktop session.
- [ ] Build and run unit and terminal integration tests on macOS and Linux with GitHub Actions for pushes and pull requests.
- [x] Add a README quick start with prerequisites, build, install, first run, uninstall and known limitations. Verify the instructions from a fresh clone and align the landing page.
- [ ] Refresh light and dark screenshots of log, status and diff using the sample repository and the updated footer.
- [x] Summarize completed milestones in `CHANGELOG.md`.
- [ ] Document contribution and testing steps in `CONTRIBUTING.md` and private vulnerability reporting in `SECURITY.md`.
- [ ] Make the repository public as a development preview. Verify anonymous access to the repository, documentation and screenshots.

## v1.0 — First stable release

Acceptance criteria:
- [ ] Run sanitizer checks and representative benchmarks on the release candidate and document the results.
- [ ] Validate Ghostty on macOS and at least one Linux terminal, including Unicode, mouse, resize, error handling and terminal restoration.
- [ ] Document memory limits, measurements, dependencies, supported Git versions/options and known limitations. Targets are either met or deviations are explicitly accepted.
- [ ] Publish native release archives and checksums; provide install/uninstall instructions and a Homebrew formula where practical.
- [ ] No known high-severity memory safety or repository mutation defects in supported workflows.

## v1.1 — Pager integration, watch mode and UI polish

Acceptance criteria:
- [ ] Add an optional pager or shell integration only with a clear input/context contract; refresh must never guess original Git arguments.
- [ ] A stream-only pager displays only what it can faithfully support, with bounded input; repository-aware refresh requires explicit context.
- [ ] Never silently install global Git configuration, intercept machine-readable Git output, or recurse into PrettyGit when invoking Git internally.
- [ ] Add an opt-in watch mode for log, status and diff. Coalesce local worktree, index and ref changes and refresh only the affected active view without polling or fetching. Preserve selection and scroll position where possible. Keep manual refresh (`r`) available when filesystem notifications are unavailable.
- [ ] Extend the shared branch header to show the repository and active view. Allow users to hide it.
- [ ] Show the selected commit's position among loaded commits in the log footer, making partial history explicit.
- [ ] Extend the log footer's position indicator to status entries, diff file/line/hunk, inspector message and help without covering content or breaking narrow terminals.
- [ ] Search paths and patch text across all files in the current diff, including unopened files. Keep the search asynchronous, cancellable and bounded in memory.
- [ ] Extend `n` and `N` to navigate individual diff occurrences, including multiple matches on one line. Emphasize only the current occurrence, open its file and scroll vertically and horizontally as needed in both unified and side-by-side layouts.
- [ ] Show the current match and total in the footer (e.g. `3/27`). Indicate when the search is still running and the count is partial.
- [ ] Document search scope and shortcuts in help and the README. Test cross-file navigation, repeated matches on one line, cancellation, no results and match visibility in both diff layouts.
- [ ] Fix trackpad stutter when scrolling through long files in unified and side-by-side diffs. Compare redraw latency before and after sustained scrolling, verify direction changes and stopping in Ghostty on macOS, and preserve mouse wheel and keyboard navigation.
- [ ] Add a one-row horizontal scrollbar for the diff pane (dim ─ track, bold ─ thumb), shown only when the widest diff line exceeds the text viewport; Left/Right scrolling remains available in the meantime.

## v1.2 — Log customization and diff context

Acceptance criteria:
- [ ] Remove the parentheses around decorations. Distinguish HEAD (green), local branches (blue), remote branches (purple) and tags (yellow). Keep labels meaningful without color.
- [ ] Keep the two-line log as the default and add a keyboard toggle for a compact log with one row per commit showing hash, subject, author and relative time. Preserve the selected commit, graph connectors, day grouping and mouse targets across layout changes.
- [ ] Show the active file path, addition and deletion counts, layout and file position in a single-line diff header. Keep the path visible when the sidebar is hidden and prioritize it on narrow terminals.
- [ ] Offer optional coloring for Conventional Commit types (`feat`, `fix`, `refactor`, `test`, `docs`, `chore`). Leave scopes, subjects and unrecognized prefixes unchanged.
- [ ] Document the new toggles in help. Test both log layouts with keyboard and mouse, resize, search and paging. Check long refs, Unicode subjects and reduced-color terminals.
