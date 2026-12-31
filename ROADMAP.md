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
- [x] Review local paths in historical benchmarks and current and past screenshots for personal or private information. Decide what to retain before making the history public.
- [x] Use a single version definition for `--version` and in-app help. Update tests and documentation to reflect the current development milestone.
- [x] Add `--no-group-by-day` to start the log without date headers. Keep grouping enabled by default and preserve the `d` toggle. Document and test both startup modes.
- [x] Show the current branch in a shared single-line header across log, status and diff. Handle detached and unborn HEAD, shorten long names and reclaim the row on small terminals.
- [x] Highlight search matches in log, status and diff. Distinguish the current match in light, dark and reduced-color themes while preserving syntax highlighting and diff line tints.
- [x] Isolate clipboard tests from the system clipboard. Verify copying by click and keyboard and the unavailable-clipboard message without a desktop session.
- [x] Add a README quick start with prerequisites, build, install, first run, uninstall and known limitations. Verify the instructions from a fresh clone and align the landing page.
- [x] Refresh light and dark screenshots of log, status and diff using the sample repository and the updated footer.
- [x] Summarize completed milestones in `CHANGELOG.md`.
- [x] Document contribution and testing steps in `CONTRIBUTING.md` and private vulnerability reporting in `SECURITY.md`.
- [x] Make the repository public as a development preview. Verify anonymous access to the repository, documentation and screenshots.

## v1.0 — First stable release

Released in v1.0.0; latest release is v1.4.0.

Acceptance criteria:
- [x] Build and run unit and terminal integration tests on macOS and Linux with GitHub Actions for pushes and pull requests.
- [x] Run sanitizer checks and representative benchmarks on the release candidate and document the results.
- [x] Validate Ghostty on macOS and at least one Linux terminal, including Unicode, mouse, resize, error handling and terminal restoration.
- [x] Document memory limits, measurements, dependencies, supported Git versions and options, and known limitations. Record the rationale for any accepted deviations from performance or memory targets.
- [x] Resolve all known high-severity memory safety and repository mutation defects in supported workflows.
- [x] Publish native release archives with checksums and install and uninstall instructions.

## v1.1 — Live refresh

Keep the active view up to date as local files and Git state change.

Released in v1.1.0.

Acceptance criteria:
- [x] Add opt-in watch mode for log, status and diff. Coalesce local worktree, index and ref notifications. Refresh only the affected active view without polling or fetching.
- [x] Preserve selection and scroll position where possible. Invalidate stale results and cancel searches affected by a refresh.
- [x] Keep manual refresh (`r`) available even when filesystem notifications are unavailable. Document the fallback and how to enable watch mode.
- [x] Test bursts of changes, unrelated events, unavailable notifications and cleanup on exit on macOS and Linux.

## v1.2 — Hierarchical file tree

Replace the flat per-directory grouping in the diff file list (and the inspector diffs reusing it) with a hierarchical file tree, so deep paths and sibling directories sharing a long prefix stop repeating one truncated header per leaf directory.

Released in v1.2.0.

Acceptance criteria:
- [x] Build the tree from the changed file paths: intermediate nodes for shared path prefixes, files nested under their directories, and the repository `Root` for root-level files. Compress single-child chains that contain no direct files into a single node, so a shared prefix is shown once instead of once per leaf directory at every depth.
- [x] Every directory node can be collapsed and expanded independently, with keyboard and mouse parity. A collapsed node shows its subtree file count and addition/deletion totals and hides the whole subtree; expanding reveals its child directories and files, indented by depth.
- [x] Preserve selection, search, refresh, scrolling and rename display across collapse and expansion: search expands the ancestors of a match and jumps to it, and refresh preserves the expanded/collapsed state of nodes that still exist.
- [x] Keep node labels distinguishable at narrow sidebar widths: the final path component stays visible (eliding the middle of long compressed labels instead of truncating the suffix), the file count stays visible, and indentation is bounded so deep nesting cannot push file names off-screen. Short labels render unchanged.
- [x] Keep the existing budgets and read-only guarantees: the tree is derived only from already-loaded file metadata, rendering stays viewport-only with no extra Git queries or polling, file selection still loads only the selected patch, and terminal restoration is unchanged.
- [x] Test deep sibling directories and single-child chains, collapsing and expanding an intermediate node by keyboard and mouse, search into a collapsed subtree, refresh preserving node state, narrow widths and resize, root-level files and renames.

## v1.3 — Persistent configuration

Let users set startup defaults in a config file instead of repeating command-line options on every run.

Released in v1.3.0.

Acceptance criteria:
- [x] Read the config from `$XDG_CONFIG_HOME/prettygit/config` when `XDG_CONFIG_HOME` is set, following the XDG rules (ignore empty or relative values), otherwise from `~/.config/prettygit/config`. A missing file simply means the built-in defaults.
- [x] Decide and document the file format (ini, TOML or JSON), weighing compatibility, readability and lightness. Keep the parser small, bounded and within the approved stack, with no new runtime dependency without explicit approval.
- [x] Read the config only once at startup, with no polling or file watching during the session. Command-line options take precedence over the config file, which takes precedence over built-in defaults; document the precedence for every key.
- [x] Cover the existing startup preferences (such as theme, watch mode, day grouping, graph and syntax highlighting); decide the exact initial key set during implementation. A malformed file or value must be reported clearly and fall back to defaults for the affected keys, without crashing or silently applying wrong values.
- [x] Never write the config automatically: preferences changed with in-app toggles during a session are not persisted, and `.gitconfig` is never modified. PrettyGit treats the file as read-only input.
- [x] Document the format, an example config and every key in the README and help. Test `XDG_CONFIG_HOME` set, unset, empty and relative, a missing file, malformed content, command-line-over-config precedence, edits during a session being ignored, and that no config file or `.gitconfig` is created or modified.

## v1.4 — Themes

Let users pick a built-in color theme instead of only following the terminal palette.

Released in v1.4.0.

Acceptance criteria:
- [x] Ship System plus three light/dark pairs: Catppuccin Latte and Mocha, Solarized Light and Dark, and Gruvbox Light and Dark. System preserves the current behavior: follow the terminal background detected as light or dark, and react when it changes.
- [x] Derive the named themes from their official palettes, each defined in a single palette table, and apply them consistently to selection, hashes and decorations, graph lanes, status letters, diff additions/deletions and inline emphasis, syntax tokens, hunk headers, missing rows, search matches, scrollbar and errors.
- [x] Follow the operating system's light/dark appearance by default: select the light or dark variant of the active theme from the detected terminal background (which terminals typically tie to the OS appearance) and switch live when it changes, without polling.
- [x] Allow customization under a `[general]` config section through `theme`, `theme_light` and `theme_dark`: a single `theme` family (`system`, `catppuccin`, `solarized`, `gruvbox`) selects its light/dark variant by the detected appearance, while separate `theme_light`/`theme_dark` variants override their side, take precedence over `theme` for that side, and may mix families. A single specific variant as `theme` pins it regardless of the detected appearance. Command-line selection takes precedence over the config file.
- [x] Let users choose the active theme at startup only, through a command-line option or the `[general]` config section, documented in help and without changing repository state. Do not offer in-session theme switching in this milestone. Keep meaning available without color alone, as today.
- [x] Degrade gracefully on terminals without truecolor or rewritable palette entries: fall back to the closest ANSI colors or the existing reduced-color behavior, keeping readable contrast in every view.
- [x] Test all seven themes across log, status, diff in both layouts and the inspector, including resize, search highlighting and reduced-color terminals. Verify OS/terminal light-dark switching including a live change, `[general]` config overrides, and unchanged terminal restoration.

## v1.5 — Continuous diff scrolling

Let scrolling flow from one file's patch into the next, in both directions, without stopping at file boundaries.

Acceptance criteria:
- [ ] Carry the unused scroll distance across the boundary: scrolling down past the last line opens the next file in file-list order and applies the remaining distance from its top; scrolling up opens the previous file and applies the remaining distance from its bottom. Fast wheel/trackpad bursts and page scrolling can cross several files in one gesture, without extra input at each boundary or lost momentum. Retain the existing single-line and hunk-jump crossing.
- [ ] Apply the same behavior in unified and side-by-side layouts, in standalone diffs and the commit inspector. The active file and its scroll position in the sidebar follow the crossing; layout and sidebar visibility are preserved.
- [ ] Stop cleanly at the first and last file, without wraparound. Cross empty, binary and mode-only patches without getting stuck.
- [ ] Load only the requested file's patch when crossing, within existing memory and cache budgets. Cancel or discard stale loads when crossing continues or reverses quickly, and do not preload every patch or grow the cache without bound on repeated back-and-forth scrolling.
- [ ] Test keyboard line/page scrolling, wheel/trackpad bursts, direction reversals mid-crossing, several consecutive short, empty and binary files, both layouts, standalone diff and inspector, plus resize and layout toggles. Compare redraw latency for sustained cross-file scrolling against within-file scrolling, and document the behavior in help and the README if keyboard semantics change.

## v1.6 — Auto updater

Let PrettyGit tell users when a newer release is available and update itself on request.

Acceptance criteria:
- [ ] Check asynchronously for a newer GitHub release, reusing the existing native archives and `SHA256SUMS`, without blocking startup or input. Bound the timeout and response size, and fail silently when offline, rate-limited or the endpoint is unreachable. Skip checks for development builds and never offer an older or equal version as an update.
- [ ] Notify the user in the UI when a newer version is available. Installing always requires explicit confirmation; never replace the executable silently. Allow disabling checks through a documented setting and checking manually on demand.
- [ ] On confirmation, download the archive for the current platform, verify its SHA-256 checksum against `SHA256SUMS` before installing, and install atomically (temporary file plus rename) preserving executable permissions. On any failure keep the previous binary working and show an actionable error; if the install directory is not writable, explain that and point to the manual install instructions.
- [ ] Never modify the inspected repository: updating touches only PrettyGit's own executable. Normal use requires no network, so every view keeps working offline or with checks disabled.
- [ ] Stay within the approved stack with no new runtime dependency without explicit approval; if a system HTTPS helper is used, fall back to notify-only plus manual instructions when it is unavailable. Document the endpoint, check frequency and opt-out in help and the README.
- [ ] Test against a local fixture server: newer, equal and older versions, checksum mismatch, corrupt or truncated archive, timeout and offline, unwritable prefix, development build and disabled checks. Verify the previous binary still runs after a failed update, on macOS and Linux.

## v1.7 — Navigation and diff scrolling

Make it easier to keep track of the current selection and read long patches.

Acceptance criteria:
- [ ] Extend the shared branch header to show the repository and active view. Allow users to hide it.
- [ ] Show the active file path, addition and deletion counts, layout and file position in a single-line diff header. Keep the path visible when the sidebar is hidden and prioritize it on narrow terminals.
- [ ] Show the selected commit’s position among loaded commits in the footer. Make partial history explicit. Include position indicators for status entries, diff files, lines and hunks, the inspector message and help when space permits.
- [ ] Fix trackpad stutter when scrolling through long files in unified and side-by-side diffs. Compare redraw latency before and after sustained scrolling, verify direction changes and stopping in Ghostty on macOS, and preserve mouse wheel and keyboard navigation.
- [ ] Show a one-row horizontal scrollbar (dim ─ track, bold ─ thumb) only when the widest diff line exceeds the text viewport. Keep Left/Right scrolling available.
- [ ] Test position indicators and scrollbar visibility across resize, sidebar toggles and both diff layouts. Preserve footer space for errors, prompts and status messages.

## v1.8 — Cross-file diff search

Find individual matches across the current comparison in both standalone diffs and the commit inspector.

Acceptance criteria:
- [ ] Search paths and patch text across all files in the current diff, including unopened files. Keep the search asynchronous, cancellable and bounded in memory.
- [ ] Cancel superseded searches on a new query, refresh or exit. Discard stale results and release patch data as the search advances.
- [ ] Extend `n` and `N` to navigate individual diff occurrences, including multiple matches on one line. Emphasize only the current occurrence, open its file and scroll vertically and horizontally as needed in both unified and side-by-side layouts.
- [ ] Show the current match and total in the footer (e.g. `3/27`). Indicate when the search is still running and the count is partial.
- [ ] Document search scope and shortcuts in help and the README. Test cross-file navigation, repeated matches on one line, cancellation, no results and match visibility in both diff layouts.

## v1.9 — Log customization

Let users choose how much history fits on screen and how refs and commit types appear.

Acceptance criteria:
- [ ] Keep the two-line log as the default and add a keyboard toggle for a compact log with one row per commit showing hash, subject, author and relative time. Preserve the selected commit, graph connectors, day grouping and mouse targets across layout changes.
- [ ] Remove the parentheses around decorations. Distinguish HEAD (green), local branches (blue), remote branches (purple) and tags (yellow). Keep labels meaningful without color.
- [ ] Offer optional coloring for Conventional Commit types (`feat`, `fix`, `refactor`, `test`, `docs`, `chore`). Leave scopes, subjects and unrecognized prefixes unchanged.
- [ ] Document the new toggles in help. Test both log layouts with keyboard and mouse, resize, search and paging. Check long refs, Unicode subjects and reduced-color terminals.

## Under consideration — not currently planned

Ideas kept for reference only; no milestone, version or schedule is assigned until revisited.

### Git pager integration

Let users open human-readable Git output in PrettyGit. Keep direct commands as the primary interface.

Acceptance criteria:
- [ ] Define and document the input contract for optional pager integration with `git log`, `git diff` and `git show`. Keep `git status` on the dedicated command or alias.
- [ ] Bound streamed input and expose only actions supported by the stream. Require explicit repository and query context for repository-aware navigation or refresh. Never infer Git arguments from formatted text.
- [ ] Never silently install global Git configuration, intercept machine-readable Git output, or recurse into PrettyGit when invoking Git internally.
- [ ] Test piped input, input limits, missing context and explicit refresh with revision ranges and pathspecs. Verify that quitting restores the terminal.

### Runtime watch toggle (`w`)

Deferred from v1.1; `--watch` remains CLI-only for now.

Acceptance criteria:
- [ ] Toggle live refresh at runtime in log, status and diff with visible state (toast/footer).
- [ ] Refresh the active view when enabling watch to close any missed-events race.
- [ ] Test repeated start/stop lifecycle under sanitizers.
- [ ] Keep manual `r` refresh unaffected.

### Runtime theme switching

Deferred from v1.4; theme selection is startup-only (command line or config) for now.

Acceptance criteria:
- [ ] Switch or cycle built-in themes at runtime in log, status, diff and the inspector, applying the new palette immediately without losing selection, scroll position or pending searches.
- [ ] Define and document how a manual in-session choice interacts with OS following and with pinned `[general]` light/dark choices.
- [ ] Never write the runtime choice back to the config file or `.gitconfig`; in-app toggles remain session-only.
- [ ] Document the keys in help. Test switching in every view and layout, after a live OS/terminal background change, and unchanged terminal restoration.
