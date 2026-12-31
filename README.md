<div align="center">

# PrettyGit

[![Release](https://img.shields.io/github/v/release/jonathanobino/prettygit)](https://github.com/jonathanobino/prettygit/releases/latest)
[![CI](https://img.shields.io/github/actions/workflow/status/jonathanobino/prettygit/ci.yml)](https://github.com/jonathanobino/prettygit/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/github/license/jonathanobino/prettygit)](LICENSE)
[![Platforms: macOS | Linux](https://img.shields.io/badge/platforms-macOS%20%7C%20Linux-blue)](#prerequisites)
[![prettygit on The Terminal Index](https://cli.masoko.net/badge/prettygit.svg)](https://cli.masoko.net/tools/prettygit/)

**See Git. Don't change it.**

A fast, lightweight terminal UI for browsing Git history and reviewing code.

Written in C · Read-only by design · macOS & Linux

![PrettyGit navigating commit history and reviewing a diff](docs/screenshots/prettygit-demo.gif)

| **~2.3 MiB** | **~34 ms** | **~40 ms** |
| :-: | :-: | :-: |
| Log memory | Log startup | Diff startup |

Benchmarked on macOS arm64, v1.3.0. [Full comparison](#performance)

</div>

## Features

- **Commit history** — Browse and search a day-grouped history, with an optional graph.
- **Working tree** — Inspect staged, unstaged, untracked and conflicted files.
- **Code review** — Unified and side-by-side diffs with syntax highlighting on by default and a collapsible file tree.
- **Commit inspector** — Explore individual commits, full messages and changes; copy the full hash in one click.
- **Live refresh** — Follow local repository changes automatically with `--watch`.
- **Themes** — System plus Catppuccin, Solarized and Gruvbox light/dark pairs, following the terminal background or pinned from `--theme` and the config file.
- **Lightweight by design** — Single native binary, bounded memory, no background daemon and no repository writes.

## Performance

![Benchmark bars: log memory and unified-diff startup for PrettyGit, Lazygit and Hunk](docs/screenshots/benchmark-comparison.svg)

Medians from 20 runs on macOS arm64 (620-commit repo, 1,000-hunk diff;
startup to expected content in a pseudo-terminal, native-viewer RSS
only). Timing caveats: [BENCHMARKS.md](BENCHMARKS.md#v13-persistent-configuration).

| Measure | PrettyGit 1.3.0 | Hunk 0.23.0 | Lazygit 0.68.0 |
| --- | ---: | ---: | ---: |
| Log startup | 34.05 ms | 209.18 ms | 1242.90 ms |
| Log RSS | 2.27 MiB | 113.70 MiB | 26.34 MiB |
| Move one commit | 1.03 ms | 23.02 ms | 3.93 ms |
| Confirm search | 4.70 ms | 19.41 ms | 7.70 ms |
| Unified diff startup | 40.49 ms | 1025.18 ms | 1130.64 ms |
| Split diff startup | 42.50 ms | 1015.61 ms | N/A |
| Show commit subject | 31.24 ms | 1053.54 ms | 1212.28 ms |

## Install

### Install from a release

With Git 2.15+ and no compiler required, the installer fetches the
latest verified binary (macOS arm64, Linux x86_64 including Arch),
checks its SHA-256 and installs it at `~/.local/bin/prettygit`;
unsupported platforms build from source. Re-run it to update.

```sh
curl -fsSL https://raw.githubusercontent.com/jonathanobino/prettygit/main/install.sh | sh
```

Custom prefix: replace `| sh` with `| sh -s -- --prefix /absolute/path`.

### First run

Run `prettygit` inside any Git repository:

```sh
cd /path/to/repository
prettygit
```

Press `?` for help, `q` to quit. `log`, `status`, `diff` and
`show HEAD` open views directly; `--help`/`--version` skip the TUI.
Works from subdirectories via Git discovery.

<details>
<summary>Uninstall (same prefix as the install)</summary>

```sh
curl -fsSL https://raw.githubusercontent.com/jonathanobino/prettygit/main/uninstall.sh | sh
# custom prefix: replace "| sh" with "| sh -s -- --prefix /absolute/path"
# from a checkout: ./uninstall.sh [--prefix /absolute/path]
```

Honors `PREFIX`/`DESTDIR`; removes only the binary, leaving your shell
profile alone.

</details>

## Usage

```sh
prettygit                       # Open the log (all refs, graph off)
prettygit log                   # Same
prettygit log --graph           # Optional commit graph
prettygit log HEAD              # History reachable from HEAD only
prettygit log --all             # History across all refs (the default)
prettygit log --no-merges -n 100
prettygit log --max-count=100    # Same as -n 100 (-n100 also accepted)
prettygit log --first-parent HEAD
prettygit log --group-by-day     # Date headers are on by default (toggle with 'd')
prettygit log --no-group-by-day  # Start without date headers (toggle with 'd')
prettygit log --no-graph         # Hide the commit graph
prettygit log --config ./prettygit.ini # Explicit config file (replaces default)
prettygit log --theme catppuccin # Startup theme (families follow light/dark)
prettygit log --theme gruvbox-light # Pin a specific variant
prettygit log --watch            # Opt-in live refresh from local changes
prettygit --watch                # Same for the default log view
prettygit log --no-watch         # Disable watch mode (overrides config)
prettygit status                 # Branch/upstream + grouped working tree
prettygit status --watch         # Live-refreshing status view
prettygit status --no-watch      # Disable watch mode (overrides config)
prettygit status --theme solarized-dark
prettygit diff                   # Unstaged changes + untracked files
prettygit diff --watch           # Live-refreshing diff view
prettygit diff --staged          # Staged changes (--cached is an alias)
prettygit diff main...HEAD       # Three-dot (merge-base) comparison
prettygit diff main..HEAD        # Two-endpoint range (same as main HEAD)
prettygit diff main HEAD -- src/ # Two-endpoint comparison, one path
prettygit diff --highlight       # Diff with syntax highlighting (default)
prettygit diff --no-highlight    # Diff without syntax highlighting
prettygit diff --untracked       # Unstaged diff with untracked files (default)
prettygit diff --no-untracked    # Unstaged tracked changes only
prettygit show HEAD              # Inspect a commit (default revision: HEAD)
prettygit show --theme gruvbox-dark HEAD
prettygit log main..HEAD -- src/
prettygit --help                 # Plain help, no TUI
prettygit --version
```

Only the options above are accepted — anything else errors rather than
passing through to Git. `-h`/`-V` are short for `--help`/`--version`.
Per-command constraints, pathspec semantics and exit codes (0/2/1) are
in [USAGE.md](USAGE.md#command-line-options).

Common to all views: `1`/`2`/`3` switch log/status/diff; `r` refreshes
from local Git state (never fetches; with `--watch`, also automatically
after ~500 ms of quiet); `/` searches, `n`/`N` jump to the
next/previous match; `?` opens help for the current view; `q` quits
(terminal state is restored).

### Keys (log and status views)

| Input | Action |
| --- | --- |
| `j`/`k`, Up/Down | Next / previous commit |
| Mouse wheel / trackpad | Scroll |
| Click | Select the commit under the pointer |
| PageUp/PageDown, `b`/Space | Page up / down |
| Home/End, `G` | First / last commit |
| `Esc` | Clear search; also closes the help modal (`?` toggles it too) |
| `g` | Toggle graph |
| `d` | Toggle day grouping (Today/Yesterday/Dec 15, 2026 headers, display only) |
| `m` | Open the selected commit's full message (log only; `m` toggles it in the inspector) |

Press `?` for the current view's full shortcut list.

Status groups Conflicted/Staged/Unstaged/Untracked; Enter toggles a
group or opens the entry — diff, untracked preview, or conflict
explanation. See [USAGE.md](USAGE.md#status-view).

### Keys (diff and inspector views)

| Input | Action |
| --- | --- |
| `Tab` / Shift-Tab | Focus file list / diff pane (footer shows `[Files]`/`[Diff]`; file-list title is bold while focused) |
| `t` | Show or hide the file list |
| `s` | Toggle unified / side-by-side |
| `H` / `h` | Toggle syntax highlighting |
| `+` / `-` | Widen / narrow the file-list pane |
| Click | Select a file, focus a pane, or (inspector header) copy the hash |
| Mouse wheel | Scroll the pane under the pointer |
| `j`/`k`, Up/Down | Previous/next file (file list) or scroll one line (diff pane) |
| PgUp/PgDn, `[`/`]` | Previous/next hunk in the diff pane (crossing into the adjacent file at either end); page up/down in the file list |
| `b`/Space | Page up/down in the focused pane |
| Home/End, `G` | File list: first/last file. Diff pane: top of the first file / bottom of the last file |
| Left/Right | Scroll long lines horizontally in the diff pane |
| Scroll past either end | Move to the adjacent file (top when moving down, bottom when moving up) |
| `m` (inspector) | Toggle the full commit message; navigation keys and wheel scroll it while shown |
| `y` (inspector) | Copy the full hash to the clipboard |
| `Esc` | Cancel/clear search; in the inspector, return to the previous view |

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
  `solarized-light`, `solarized-dark`, `gruvbox-light`, `gruvbox-dark`.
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
| `general` | `theme` | `system` | `--theme NAME` | Theme family (follows light/dark) or specific variant (pins it) |
| `general` | `theme_light` | unset | `--theme NAME` | Light-side variant or family; overrides `theme` for the light side |
| `general` | `theme_dark` | unset | `--theme NAME` | Dark-side variant or family; overrides `theme` for the dark side |
| `log` | `graph` | `false` | `--graph` / `--no-graph` | Show commit topology |
| `log` | `group_by_day` | `true` | `--group-by-day` / `--no-group-by-day` | Local-date headers |
| `diff` | `highlight` | `true` | `--highlight` / `--no-highlight` | Syntax highlighting in diffs and the inspector |
| `diff` | `untracked` | `true` | `--untracked` / `--no-untracked` | Include untracked files in the unstaged diff |

### Themes

The built-in themes are `system`, the three light/dark pairs
`catppuccin` (Latte/Mocha), `solarized` (Light/Dark) and `gruvbox`
(Light/Dark, medium contrast). Use `--theme NAME` on log, status, diff or
show, or set keys under `[general]`:

- A family (`system`, `catppuccin`, `solarized`, `gruvbox`) follows the
  detected terminal background: the OSC 11 reply when available,
  falling back to `COLORFGBG` at startup. A live light/dark change
  switches to the other side without polling; press `r` to re-query the
  background.
- A specific variant (`catppuccin-latte`, `catppuccin-mocha`,
  `solarized-light`, `solarized-dark`, `gruvbox-light`, `gruvbox-dark`)
  pins the palette regardless of the terminal background.
- `theme_light`/`theme_dark` override their side and may mix families;
  a side variant must match its side. CLI `--theme` replaces all theme
  config keys. Invalid config values warn per key and fall back only for
  that key; config is read once at startup.
- `system` preserves the previous colors exactly. Named themes come from
  the official palettes plus derived diff/inline tints. On terminals
  that cannot rewrite palette entries, named themes quantize to the
  closest xterm-256 colors, and on 8/16-color terminals to the closest
  standard ANSI colors for the semantic foregrounds, while diff tints
  and selection fall back to the existing reduced-color behavior.
  Search matches remain underline (bold for the current match), not a
  separate theme color.

## Development

C17, system ncurses (wide-character API), POSIX, Make and the native
Git CLI (macOS/Linux). Strictly read-only — argv Git, no shell, no
repository writes. Detection, the CI matrix and tested versions are in
[USAGE.md](USAGE.md#prerequisites-and-platforms).

### Build from source

#### Prerequisites

- Git 2.15+, GNU Make (3.81-compatible), a C17 compiler and the ncurses
  development headers (`xcode-select --install` on macOS 14+; your
  distribution's ncurses package on Linux).

```sh
git clone https://github.com/jonathanobino/prettygit.git
cd prettygit
make release
./prettygit --version
```

`make` builds for development, `make release` the optimized, stripped
binary above. `./install.sh` installs this checkout (custom prefix:
`./install.sh --prefix /absolute/path`), or use Make directly (default
prefix `/usr/local`, `DESTDIR` supported):

```sh
make install PREFIX="$HOME/.local"
```

### Development targets

```sh
make            # debug build -> ./prettygit
make test       # unit tests + pty integration tests on temp repositories
make sanitize   # ASan/UBSan unit tests + smoke integration run
make bench      # release build + reproducible benchmarks (see BENCHMARKS.md)
make run        # build and open the log in the current repository
make clean
```

Overrides supported: `CC`, `CFLAGS`, `CPPFLAGS`, `LDFLAGS`, `PREFIX`,
`DESTDIR`, `NCURSES_CFLAGS`, `NCURSES_LIBS`.

## Documentation

[USAGE.md](USAGE.md) (details, limits, known limitations, `--watch`,
themes) · [BENCHMARKS.md](BENCHMARKS.md) ·
[CHANGELOG.md](CHANGELOG.md) · [CONTRIBUTING.md](CONTRIBUTING.md) ·
[SECURITY.md](SECURITY.md) · [SPEC.md](SPEC.md) ·
[ROADMAP.md](ROADMAP.md) · [AGENTS.md](AGENTS.md)

## License

PrettyGit is released under the [MIT License](LICENSE).
Copyright (c) 2026 Jonathan Obino.
