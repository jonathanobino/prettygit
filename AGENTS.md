# AGENTS.md

- Read `SPEC.md` and the relevant `ROADMAP.md` milestone before implementing. Work only on the requested scope; do not implement future milestones speculatively.
- Use C17, POSIX, ncurses wide-character APIs, Git CLI and Make 3.81-compatible syntax. No new dependencies without approval.
- Keep PrettyGit read-only: never modify repository files, index, refs, config or remote state. Invoke Git with argv-based process execution, never a shell-built command.
- Keep modules focused, interfaces small and ownership explicit. Prefer simple composition; avoid speculative abstractions, duplication and unnecessary refactors.
- Bound memory, subprocess output and caches. Load data lazily; render only the viewport; avoid polling and unnecessary redraws. Handle errors, cancellation and cleanup, including terminal restoration.
- Preserve keyboard/mouse parity, resize behavior, Unicode handling and existing CLI contracts. Treat repository data as untrusted text.
- Write focused tests for changed behavior and relevant edge cases. Avoid redundant tests. Run only the checks necessary to verify the affected behavior; rerun only failed or affected checks. Use ASan/UBSan for changes affecting memory ownership or parsing.
- Measure affected performance paths when changing loading, caching or rendering. Do not claim unmeasured results.
- Follow existing style. Do not commit, push or change unrelated files unless requested. Report changes, actual checks/results, and remaining limitations concisely.
