# AGENTS.md

- Before implementing, read the relevant sections of `SPEC.md` and the current task's `ROADMAP.md` milestone. Reuse unchanged context. Stay within the requested scope.
- Use C17, POSIX, ncurses wide-character APIs, Git CLI and Make 3.81-compatible syntax. No new dependencies without approval.
- Keep PrettyGit read-only: never modify repository files, index, refs, config or remote state. Invoke Git with argv-based process execution, never a shell-built command.
- Keep modules focused, interfaces small and ownership explicit. Prefer simple composition; avoid speculative abstractions, duplication and unnecessary refactors.
- Bound memory, subprocess output and caches. Load data lazily; render only the viewport; avoid polling and unnecessary redraws. Handle errors, cancellation and cleanup, including terminal restoration.
- Preserve keyboard/mouse parity, resize behavior, Unicode handling and existing CLI contracts. Treat repository data as untrusted text.
- Follow existing style. Do not commit, push or change unrelated files unless requested. Report changes, actual checks/results, and remaining limitations concisely.

## Delegation

- Use subagents only when they materially reduce context or enable independent work.
- Delegate bounded exploration to `explore` and independent implementation tasks to `general`.
- Use `reviewer` once after substantial implementation or when explicitly requested.
- Do not delegate trivial changes, duplicate analysis or repeat completed verification.


## Verification

- For prose-only edits, review the scoped diff and run `git diff --check` on those files. Skip builds, tests and benchmarks.
- Reuse existing coverage. Add focused tests for uncovered behavior, regressions and relevant edge cases. Batch related edits, then run the smallest check that exercises the change once. Rerun only failed or affected checks.
- For C units, use `make -s build/test_prettygit && ./build/test_prettygit`. For CLI or UI changes, run the relevant `tests/integration.py` functions with the temporary fixtures used in `main()`. Check `FAILURES`. `PG_QUICK=1` runs smoke tests only.
- Use ASan/UBSan for ownership or parsing changes. Measure only affected loading, caching or rendering paths in release mode. Report measured results only.
- Reserve full suites and benchmark matrices for explicit requests, milestone closure or changes requiring broad coverage. `make test` already runs units and full integration. `make sanitize` runs sanitized units and smoke tests. Avoid duplicate runs and forced rebuilds.
- Keep verbose output in temporary logs. Preserve exit status and read only summaries or relevant failure excerpts. Reuse logs instead of rerunning commands for output.
