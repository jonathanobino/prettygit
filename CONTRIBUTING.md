# Contributing to PrettyGit

PrettyGit is a lightweight, read-only terminal Git viewer. Contributions
should preserve its read-only contract, bounded resource use, responsive UI
and small dependency set. Read [SPEC.md](SPEC.md), [ROADMAP.md](ROADMAP.md)
and [AGENTS.md](AGENTS.md) before changing behavior.

## Requirements

Follow the [README prerequisites](README.md#prerequisites): Git, GNU Make, a
C17 compiler and the ncurses development headers. Python 3 is required only
for the integration tests and benchmarks, not for the binary. Building and
running sanitizer checks also requires ASan/UBSan support from the compiler
(LeakSanitizer is enabled on Linux and unavailable on macOS).

## Development workflow

1. Build the debug binary with `make` and check `./prettygit --version` and
   `./prettygit --help`.
2. Keep each change focused on the requested roadmap item or behavior. Avoid
   unrelated refactors and new dependencies without discussing them first.
3. Follow the existing C17/POSIX style and GNU Make 3.81 compatibility. Use
   the ncurses wide-character APIs for rendering. Invoke Git with argv-based
   process execution, never a shell-built command, and never modify
   repository files, the index, refs, config or remote state.
4. Treat repository data as untrusted text. Sanitize control characters,
   bound captured output, caches and memory, and restore the terminal on
   every exit and error path.
5. Add focused tests for new behavior, regressions and relevant edge cases.
   Update documentation, CLI help and the in-app help when behavior changes.
   When completing a roadmap item, update its checkbox in
   [ROADMAP.md](ROADMAP.md) and add a note to [CHANGELOG.md](CHANGELOG.md).

## Testing

Run the smallest check that exercises your change, then run the relevant
broader suite before opening a pull request.

```sh
# Fast deterministic unit tests
make -s build/test_prettygit && ./build/test_prettygit

# Pseudo-terminal integration tests on temporary repositories
python3 tests/integration.py ./prettygit

# Smoke subset used by the sanitizer target
PG_QUICK=1 python3 tests/integration.py ./prettygit

# Full local suite: unit tests plus full integration tests
make test

# ASan/UBSan unit tests plus smoke integration
make sanitize
```

- Unit tests live in `tests/test_prettygit.c` and cover parsers, layout math,
  bounded buffers, option handling, subprocess execution and clipboard
  behavior. Pin time and locale expectations when output is locale-dependent.
- Integration tests live in `tests/integration.py` and drive the binary in a
  pseudo-terminal against temporary Git repositories created for each run.
  They must never use a real repository or the system clipboard. Clipboard
  coverage uses temporary `PATH` shims; keep it isolated that way.
- Use `PRETTYGIT_BIN=/path/to/binary` or pass the binary as the first
  argument to test a specific build. The integration script prints a check
  and failure summary and exits nonzero on failure.
- For changes to loading, caching, rendering or startup, run
  `make bench` on a release build and record the platform, build mode,
  fixture and method as described in [BENCHMARKS.md](BENCHMARKS.md). Do not
  compare sanitizer memory measurements with release targets.
- Documentation-only changes do not need builds or tests; review the scoped
  diff and run `git diff --check`.

## Pull requests

Before opening a pull request:

- Check `git status` and ensure only intended source, test and documentation
  files are changed; build outputs are ignored by `.gitignore`.
- Summarize the behavior change, the tests or checks run and any remaining
  limitations.
- Keep security reports out of public issues and pull requests; follow
  [SECURITY.md](SECURITY.md) instead.
- Use concise imperative commit messages; existing history uses scoped
  prefixes such as `feat(ui):`, `fix(diff):`, `test:` and `docs:`.
