#!/usr/bin/env python3
"""Integration tests for PrettyGit.

Runs the built binary in a pseudo-terminal against temporary Git repositories
(never a real one) and checks CLI behaviour, scope handling, search, graph,
refresh, resize, small terminals, empty repositories, subprocess failure and
read-only repository integrity.

Usage: python3 tests/integration.py [path-to-prettygit]
Environment:
  PG_QUICK=1          only the smoke subset (used by `make sanitize`)
  PRETTYGIT_BIN=...   binary path override (otherwise argv[1] or ./prettygit)
"""

import atexit
import fcntl
import hashlib
import os
import pty
import re
import select
import shlex
import shutil
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import termios
import time

BIN = os.path.abspath(
    os.environ.get("PRETTYGIT_BIN")
    or (sys.argv[1] if len(sys.argv) > 1 else "./prettygit")
)
QUICK = os.environ.get("PG_QUICK") == "1"

VERSION_HEADER = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "src", "version.h"
)


def source_version():
    with open(VERSION_HEADER, "r", encoding="utf-8") as handle:
        match = re.search(
            r'#define\s+PRETTYGIT_VERSION\s+"([^"]+)"', handle.read()
        )
    if not match:
        raise RuntimeError("PRETTYGIT_VERSION not found in src/version.h")
    return match.group(1)


VERSION = source_version()

# Isolate HOME and XDG_CONFIG_HOME by default so machine-local Git or
# PrettyGit config cannot make the suite nondeterministic. Tests that need
# specific values override them (None removes a variable).
ISOLATED_ENV_ROOT = tempfile.mkdtemp(prefix="prettygit-env-")
ISOLATED_HOME = os.path.join(ISOLATED_ENV_ROOT, "home")
ISOLATED_XDG = os.path.join(ISOLATED_ENV_ROOT, "xdg")
os.makedirs(ISOLATED_HOME, exist_ok=True)
os.makedirs(ISOLATED_XDG, exist_ok=True)
atexit.register(shutil.rmtree, ISOLATED_ENV_ROOT, True)

FAILURES = []
CHECKS = 0


def check(condition, label):
    global CHECKS
    CHECKS += 1
    if not condition:
        FAILURES.append(label)
        print("FAIL: %s" % label)
    else:
        print("ok: %s" % label)


def base_env(extra=None):
    env = dict(os.environ)
    env["HOME"] = ISOLATED_HOME
    env["XDG_CONFIG_HOME"] = ISOLATED_XDG
    env.update(
        {
            "GIT_AUTHOR_NAME": "Alex Tester",
            "GIT_AUTHOR_EMAIL": "alex@example.com",
            "GIT_COMMITTER_NAME": "Alex Tester",
            "GIT_COMMITTER_EMAIL": "alex@example.com",
            "TERM": "xterm-256color",
            "LANG": "en_US.UTF-8",
        }
    )
    for key, value in (extra or {}).items():
        if value is None:
            env.pop(key, None)
        else:
            env[key] = value
    return env


def utf8_locale_env():
    """LC_ALL override with an available UTF-8 locale, best effort.

    base_env already sets LANG, but platforms without that exact locale
    silently fall back to C; pinning LC_ALL keeps the Unicode graph
    assertions deterministic when any UTF-8 locale exists. Both the
    ".UTF-8" and ".utf8"/"C.utf8" spellings occur in the wild.
    """
    try:
        listing = subprocess.run(
            ["locale", "-a"], stdout=subprocess.PIPE, timeout=10
        ).stdout.decode(errors="replace")
    except (OSError, subprocess.TimeoutExpired):
        return {}
    for name in listing.split():
        lowered = name.lower()
        if lowered.endswith(".utf-8") or lowered.endswith(".utf8"):
            return {"LC_ALL": name}
    return {}


CLIPBOARD_TOOLS = ("pbcopy", "wl-copy", "xclip", "xsel")


def clipboard_shim(root):
    """Return env vars and a file path for clipboard tools that record stdin.

    The shims are placed first in PATH so tests never touch the real system
    clipboard, even on a desktop session.
    """
    bin_dir = os.path.join(root, "clipboard-bin")
    os.makedirs(bin_dir, exist_ok=True)
    for tool in CLIPBOARD_TOOLS:
        path = os.path.join(bin_dir, tool)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write("#!/bin/sh\ncat > \"$PG_CLIPBOARD_FILE\"\n")
        os.chmod(path, 0o755)
    clip_file = os.path.join(root, "clipboard.txt")
    env = {
        "PATH": bin_dir + os.pathsep + os.environ.get("PATH", ""),
        "PG_CLIPBOARD_FILE": clip_file,
    }
    return env, clip_file


def clipboardless_env(root):
    """Return an environment with Git but no clipboard tool on PATH."""
    bin_dir = os.path.join(root, "clipboardless-bin")
    os.makedirs(bin_dir, exist_ok=True)
    link = os.path.join(bin_dir, "git")
    if not os.path.exists(link):
        os.symlink(shutil.which("git"), link)
    return {"PATH": bin_dir}


def read_clipboard(path):
    try:
        with open(path, "r", encoding="utf-8") as handle:
            return handle.read()
    except FileNotFoundError:
        return None


def git(repo, *args, env_extra=None, check_rc=True):
    env = base_env(env_extra)
    result = subprocess.run(
        ["git"] + list(args),
        cwd=repo,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=30,
    )
    if check_rc and result.returncode != 0:
        raise RuntimeError(
            "git %s failed: %s" % (args, result.stderr.decode("utf-8", "replace"))
        )
    return result


def commit(repo, message, timestamp, author="Alex Tester"):
    env = {
        "GIT_AUTHOR_DATE": "%d +0000" % timestamp,
        "GIT_COMMITTER_DATE": "%d +0000" % timestamp,
        "GIT_AUTHOR_NAME": author,
    }
    git(repo, "commit", "-q", "--allow-empty", "-m", message, env_extra=env)


def make_repo(path):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    t0 = 1700000000
    commit(path, "first ✨ ✅ unicode subject", t0)
    commit(path, "second ordinary commit", t0 + 3600)
    git(path, "checkout", "-q", "-b", "feature")
    commit(path, "feature only change", t0 + 7200)
    git(path, "checkout", "-q", "main")
    commit(path, "main work", t0 + 10800)
    merge_env = {
        "GIT_AUTHOR_DATE": "%d +0000" % (t0 + 14400),
        "GIT_COMMITTER_DATE": "%d +0000" % (t0 + 14400),
    }
    git(
        path,
        "merge",
        "-q",
        "--no-ff",
        "feature",
        "-m",
        "merge feature branch",
        env_extra=merge_env,
    )
    git(path, "tag", "v1.0")
    commit(path, "long " + "x" * 160 + " tail", t0 + 18000)
    os.makedirs(os.path.join(path, "src"))
    os.makedirs(os.path.join(path, "sub"))
    with open(os.path.join(path, "src", "code.txt"), "w") as handle:
        handle.write("hello\n")
    git(path, "add", "src/code.txt")
    commit_env = {
        "GIT_AUTHOR_DATE": "%d +0000" % (t0 + 18900),
        "GIT_COMMITTER_DATE": "%d +0000" % (t0 + 18900),
    }
    git(path, "commit", "-q", "-m", "add src/code.txt", env_extra=commit_env)
    # A commit reachable only from another branch (for scope tests).
    git(path, "checkout", "-q", "-b", "other", "HEAD~3")
    commit(path, "other branch secret", t0 + 21600)
    git(path, "checkout", "-q", "main")
    return path


def _file_fingerprint(path):
    """Content hash of a regular file, without following symlinks."""
    if os.path.islink(path):
        target = os.readlink(path)
        return "link:" + hashlib.sha256(os.fsencode(target)).hexdigest()
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def repo_snapshot(repo):
    """State that a read-only viewer must never change.

    Beyond porcelain status, refs and the index, fingerprint the local
    Git config and every worktree file: porcelain stays identical when
    the content of an already-modified file changes, so status alone
    would miss such a write. Symlinks are hashed by their target text
    (never followed); other special files are recorded by type only.
    """
    snapshot = {}
    snapshot["status"] = git(repo, "status", "--porcelain=v1").stdout
    snapshot["refs"] = git(
        repo, "for-each-ref", "--format=%(refname) %(objectname)"
    ).stdout
    snapshot["head"] = git(repo, "rev-parse", "HEAD").stdout
    git_dir = git(repo, "rev-parse", "--git-dir").stdout.decode().strip()
    if not os.path.isabs(git_dir):
        git_dir = os.path.join(repo, git_dir)
    index = os.path.join(git_dir, "index")
    snapshot["index_hash"] = (
        _file_fingerprint(index) if os.path.exists(index) else None
    )
    config = os.path.join(git_dir, "config")
    snapshot["config_hash"] = (
        _file_fingerprint(config) if os.path.isfile(config) else None
    )
    git_dir_abs = os.path.abspath(git_dir)
    worktree = {}
    for dirpath, dirnames, filenames in os.walk(repo):
        dirnames[:] = sorted(
            name for name in dirnames
            if os.path.abspath(os.path.join(dirpath, name)) != git_dir_abs
        )
        # Symlinks to directories show up here; os.walk does not descend.
        for name in dirnames:
            path = os.path.join(dirpath, name)
            if os.path.islink(path):
                worktree[os.path.relpath(path, repo)] = _file_fingerprint(path)
        for name in sorted(filenames):
            path = os.path.join(dirpath, name)
            mode = os.lstat(path).st_mode
            if stat.S_ISREG(mode) or stat.S_ISLNK(mode):
                worktree[os.path.relpath(path, repo)] = _file_fingerprint(path)
            else:
                worktree[os.path.relpath(path, repo)] = "type:%o" % stat.S_IFMT(mode)
    snapshot["worktree"] = worktree
    return snapshot


class PtySession:
    def __init__(self, args, cwd, cols=80, lines=24, env_extra=None):
        self.master, self.slave = pty.openpty()
        self.set_winsize(cols, lines)
        self.original_termios = termios.tcgetattr(self.slave)
        env = base_env(env_extra)
        # macOS ncurses needs UTF-8 for glyph assertions. An inherited
        # LC_ALL=C would override the fixture's LANG.
        if sys.platform == "darwin" and "LC_ALL" not in (env_extra or {}):
            env["LC_ALL"] = env["LANG"]
        self.proc = subprocess.Popen(
            [BIN] + list(args),
            cwd=cwd,
            stdin=self.slave,
            stdout=self.slave,
            stderr=self.slave,
            env=env,
            start_new_session=True,
            close_fds=True,
        )
        self.output = b""
        self.cols = cols
        self.lines = lines

    def set_winsize(self, cols, lines):
        self.cols = cols
        self.lines = lines
        fcntl.ioctl(
            self.slave,
            termios.TIOCSWINSZ,
            struct.pack("HHHH", lines, cols, 0, 0),
        )

    def resize(self, cols, lines):
        self.set_winsize(cols, lines)
        try:
            os.kill(self.proc.pid, signal.SIGWINCH)
        except OSError:
            pass

    def read_until(self, needle, timeout=6.0, *, plain=False):
        if isinstance(needle, str):
            needle = needle.encode("utf-8")
        def found():
            return needle in (without_styles(self.output) if plain else self.output)

        deadline = time.time() + timeout
        while time.time() < deadline:
            if found():
                return True
            if self.proc.poll() is not None:
                self.drain(0.3)
                return found()
            r, _, _ = select.select([self.master], [], [], 0.15)
            if r:
                try:
                    data = os.read(self.master, 65536)
                except OSError:
                    data = b""
                if data:
                    self.output += data
                elif self.proc.poll() is not None:
                    break
        return found()

    def drain(self, seconds=0.45):
        deadline = time.time() + seconds
        start = len(self.output)
        while time.time() < deadline:
            try:
                r, _, _ = select.select([self.master], [], [], 0.1)
            except (OSError, ValueError):
                break
            if r:
                try:
                    data = os.read(self.master, 65536)
                except OSError:
                    break
                if not data:
                    break
                self.output += data
        return self.output[start:]

    def send(self, data):
        if isinstance(data, str):
            data = data.encode("utf-8")
        os.write(self.master, data)

    def wait_exit(self, timeout=6.0):
        # Keep draining the master while waiting: a pty has a small output
        # buffer, and a child blocked writing to it cannot exit until the
        # parent reads (a real terminal drains continuously).
        deadline = time.time() + timeout
        while time.time() < deadline:
            rc = self.proc.poll()
            if rc is not None:
                return rc
            self.drain(0.1)
        rc = self.proc.poll()
        if rc is not None:
            return rc
        self.proc.kill()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            pass
        return None

    def quit(self):
        if self.proc.poll() is None:
            self.send(b"q")
        rc = self.wait_exit()
        self.drain(0.25)
        return rc

    def close(self):
        for fd in (self.master, self.slave):
            try:
                os.close(fd)
            except OSError:
                pass


def plain_run(args, cwd, env_extra=None):
    return subprocess.run(
        [BIN] + list(args),
        cwd=cwd,
        env=base_env(env_extra),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=15,
    )


def test_plain_cli(repo):
    result = plain_run(["--help"], repo)
    check(result.returncode == 0, "--help exits 0 without a TUI")
    check(b"--graph" in result.stdout and b"--first-parent" in result.stdout,
          "--help documents the supported log options")
    check(b"--watch" in result.stdout,
          "--help documents opt-in watch mode")
    check(("PrettyGit %s" % VERSION).encode() in result.stdout,
          "--help reports the shared version")

    result = plain_run(["log", "--help"], repo)
    check(result.returncode == 0, "log --help exits 0")

    result = plain_run(["--version"], repo)
    check(result.returncode == 0
          and ("prettygit %s\n" % VERSION).encode() == result.stdout,
          "--version prints the version from src/version.h")

    result = plain_run(["log", "--pretty=raw"], repo)
    check(result.returncode != 0, "unsupported option fails nonzero")
    check(b"unsupported option" in result.stderr,
          "unsupported option is reported explicitly")

    result = plain_run(["log", "-n", "abc"], repo)
    check(result.returncode != 0, "invalid -n value fails nonzero")

    result = plain_run(["status", "--porcelain"], repo)
    check(result.returncode != 0 and b"takes no arguments" in result.stderr,
          "status rejects unsupported arguments explicitly")

    result = plain_run(["status", "--help"], repo)
    check(result.returncode == 0, "status --help exits 0")

    result = plain_run(["status"], repo)
    check(result.returncode != 0 and b"terminal" in result.stderr,
          "status needs a terminal like the log view")

    result = plain_run(["diff"], repo)
    check(result.returncode != 0 and b"terminal" in result.stderr,
          "diff needs a terminal like the other views")

    result = plain_run(["diff", "--color=always"], repo)
    check(result.returncode != 0 and b"unsupported option" in result.stderr,
          "diff rejects unsupported options explicitly")

    result = plain_run(["diff", "--help"], repo)
    check(result.returncode == 0 and b"--staged" in result.stdout,
          "diff --help documents diff options")

    result = plain_run(["show", "HEAD"], repo)
    check(result.returncode != 0 and b"terminal" in result.stderr,
          "show needs a terminal like the other views")

    result = plain_run(["show", "HEAD", "extra"], repo)
    check(result.returncode != 0 and b"at most one revision" in result.stderr,
          "show rejects extra arguments explicitly")

    result = plain_run(["show", "--help"], repo)
    check(result.returncode == 0 and b"show" in result.stdout,
          "show --help exits 0")

    result = plain_run(["show", "--watch"], repo)
    check(result.returncode != 0 and b"--watch is not supported"
          in result.stderr, "show --watch is rejected explicitly")

    # No TUI command may write to a pipe or touch global git config.
    for args in (["log"], ["status"], ["diff"], ["show", "HEAD"]):
        result = plain_run(args, repo)
        check(result.returncode != 0 and result.stdout == b"",
              "piped %s fails cleanly with no stdout" % args[0])
    tmp_home = tempfile.mkdtemp(prefix="prettygit-home-")
    try:
        plain_run(["--version"], repo, env_extra={"HOME": tmp_home})
        plain_run(["status"], repo, env_extra={"HOME": tmp_home})
        check(not os.path.exists(os.path.join(tmp_home, ".gitconfig")),
              "no global git config is created or modified")
    finally:
        shutil.rmtree(tmp_home, ignore_errors=True)

    result = plain_run(["diff", "--no-untracked", "--staged"], repo)
    check(result.returncode != 0 and b"--no-untracked only applies" in result.stderr,
          "--no-untracked is rejected outside the unstaged diff")

    result = plain_run([], repo)
    check(result.returncode != 0 and b"terminal" in result.stderr,
          "no TUI and clean error without a usable terminal")

    outside = tempfile.mkdtemp(prefix="prettygit-outside-")
    try:
        session = PtySession([], outside)
        found = session.read_until("not a git repository", timeout=5)
        rc = session.wait_exit()
        check(found, "outside a repository reports the Git error")
        check(rc not in (0, None), "outside a repository exits nonzero")
        session.close()
    finally:
        shutil.rmtree(outside, ignore_errors=True)


def test_basic_session(repo):
    before_termios = None
    # Minimal Linux installations may only provide the C UTF-8 locale.
    env = {"LC_ALL": "C.UTF-8"} if sys.platform.startswith("linux") else None
    session = PtySession([], repo, env_extra=env)
    try:
        before_termios = session.original_termios
        check(session.read_until("merge feature branch"),
              "default view shows newest-first history across refs")
        check(session.read_until("other branch secret"),
              "default view includes commits from all refs")
        check(session.read_until("Alex Tester"),
              "author metadata is shown on the second line")
        check(session.read_until("v1.0"),
              "ref decorations are shown")
        check(session.read_until("✨") and session.read_until("✅"),
              "log preserves emoji in commit subjects")
        marker = "▎".encode()
        check(session.output.count(marker) == 2,
              "selection marks both lines of one commit")
        initial = session.output
        session.send("j")
        redraw = session.drain()
        check(marker in redraw, "selection marker follows keyboard navigation")
        check(len(session.output) > len(initial),
              "j redraws with the next commit selected")
        session.send("k")
        session.drain()
        session.send("?")
        check(session.read_until("Search (loaded commits only)"),
              "? opens help")
        session.output = b""
        session.drain(0.4)
        # The same-frame emoji overlay pass must not repaint commit
        # subjects from the view behind over the modal box.
        check(b"\xe2\x9c\xa8" not in session.output and
              b"\xe2\x9c\x85" not in session.output,
              "help modal hides the emoji of the view behind it")
        session.send("\x1b")
        session.drain()
        rc = session.quit()
        check(rc == 0, "q exits 0")
        check(b"1049l" in session.output,
              "alternate screen is restored on exit")
        # The slave termios must be back to its pre-launch state. (macOS
        # ncurses leaves one extra lflag bit set even in stock programs, so
        # compare the user-visible mode flags: echo/canonical/signals.)
        now_termios = termios.tcgetattr(session.slave)
        mode_mask = termios.ECHO | termios.ICANON | termios.ISIG
        check(
            (now_termios[3] & mode_mask) == (before_termios[3] & mode_mask),
            "terminal settings are restored on exit",
        )
    finally:
        session.close()


def test_scope(repo):
    session = PtySession(["log", "HEAD"], repo)
    try:
        check(session.read_until("merge feature branch"),
              "explicit HEAD shows HEAD history")
        session.drain(0.6)
        check(b"other branch secret" not in session.output,
              "explicit HEAD does not add --all")
        session.quit()
    finally:
        session.close()

    session = PtySession(["log", "-n", "1", "HEAD"], repo)
    try:
        check(session.read_until("add src/code.txt"),
              "-n 1 shows the newest commit")
        session.send("\x1b[6~")  # PageDown must not go past the -n limit
        session.drain(0.6)
        check(b"merge feature branch" not in session.output,
              "-n 1 is respected by paging")
        session.quit()
    finally:
        session.close()

    session = PtySession(["log", "--no-merges", "HEAD"], repo)
    try:
        check(session.read_until("main work"), "--no-merges shows history")
        session.drain(0.6)
        check(b"merge feature branch" not in session.output,
              "--no-merges excludes merge commits")
        session.quit()
    finally:
        session.close()

    session = PtySession(["log", "--first-parent", "HEAD"], repo)
    try:
        check(session.read_until("add src/code.txt"),
              "--first-parent shows history")
        session.drain(0.6)
        check(b"feature only change" not in session.output,
              "--first-parent excludes side-branch commits")
        session.quit()
    finally:
        session.close()

    session = PtySession(["log", "HEAD", "--", "src"], repo)
    try:
        check(session.read_until("add src/code.txt"),
              "pathspec shows commits touching the path")
        session.drain(0.6)
        check(b"merge feature branch" not in session.output,
              "pathspec restricts history to matching commits")
        session.quit()
    finally:
        session.close()

    session = PtySession(["log", "HEAD", "--", "no-such-path"], repo)
    try:
        # No file under this pathspec has ever changed: empty state, exits.
        check(session.read_until("No commits"),
              "pathspec with no matching commits shows an empty state")
        rc = session.quit()
        check(rc == 0, "empty pathspec result still exits cleanly with q")
    finally:
        session.close()

    # Invocation from a subdirectory uses Git discovery.
    session = PtySession(["log", "HEAD"], os.path.join(repo, "sub"))
    try:
        check(session.read_until("add src/code.txt"),
              "invocation from a subdirectory finds the repository")
        session.quit()
    finally:
        session.close()


def test_log_redraw(root):
    repo = os.path.join(root, "long-ref")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    commit(repo, "first row", 1700000000)
    commit(repo, "second row", 1700000010)
    git(repo, "tag", "release-" + "x" * 100 + "-tailref")
    trace = os.path.join(root, "log.trace")
    session = PtySession([], repo, cols=80, env_extra={"GIT_TRACE": trace})
    try:
        check(session.read_until("release-") and session.read_until("first row")
              and b"tailref" not in session.output,
              "long ref is clipped without displacing the next commit")
        before = os.path.getsize(trace)
        session.send("j")
        session.drain(0.2)
        session.send("/tailref\r")
        check(session.read_until("1 match"), "search finds the clipped ref suffix")
        session.resize(220, 24)
        check(session.read_until("-tailref", plain=True), "wider log restores the full ref")
        session.quit()
        check(before > 0 and os.path.getsize(trace) == before,
              "log navigation, local search and resize run no more Git commands")
    finally:
        session.close()


def test_graph(repo):
    force_utf8 = utf8_locale_env()
    session = PtySession(["log", "--graph"], repo, env_extra=force_utf8)
    try:
        check(session.read_until("merge feature branch"),
              "graph mode shows history")
        session.drain(0.6)
        if force_utf8:
            check(b"\xe2\x97\x8f" in session.output,
                  "graph mode draws rounded commit markers")
            check(b"\xe2\x94\x82" in session.output
                  or b"\xe2\x95\xaf" in session.output,
                  "graph mode preserves connector lines")
        else:
            check(b"*" in session.output or b"\xe2\x97\x8f" in
                  session.output,
                  "graph mode draws commit markers")
        session.quit()
    finally:
        session.close()

    # Terminals without a UTF-8 locale keep Git's ASCII graph.
    session = PtySession(["log", "--graph"], repo, env_extra={"LC_ALL": "C"})
    try:
        check(session.read_until("merge feature branch"),
              "ASCII graph fallback shows history")
        session.drain(0.6)
        check(b"*" in session.output, "ASCII fallback draws commit markers")
        check(b"\xe2\x97\x8f" not in session.output,
              "ASCII fallback keeps plain connector lines")
        session.quit()
    finally:
        session.close()

    # Toggling with g inside the default (non-graph) view.
    session = PtySession([], repo)
    try:
        check(session.read_until("merge feature branch"),
              "pre-toggle view loads")
        session.output = b""
        session.send("g")
        session.drain(0.8)
        check(b"*" in session.output or b"\xe2\x97\x8f" in session.output,
              "g toggles the graph on")
        session.quit()
    finally:
        session.close()


DATE_RE = re.compile(rb"[A-Z][a-z]{2} \d{2}, \d{4}")


def local_date(ts):
    return time.strftime("%b %d, %Y", time.localtime(ts))


def without_styles(output):
    return re.sub(rb"\x1b(?:\(B|\[[0-9;]*m)", b"", output)


def repaint_screen(session, settle=0.7):
    """Force a full terminal repaint and return the plain redrawn screen."""
    session.output = b""
    session.resize(session.cols, session.lines)
    session.drain(settle)
    return without_styles(session.output)


def test_footer(repo):
    for env in ({"COLORFGBG": "0;15"}, {"COLORFGBG": "15;0"}, {"TERM": "xterm"}):
        session = PtySession([], repo, env_extra=env)
        try:
            session.read_until("quit")
            output = session.output
            check(re.search(rb"\x1b\[(?:0;)?1m(?:\x1b\[[0-9;]*m)*j/k"
                            rb"(?:\x1b(?:\(B|\[[0-9;]*m))+ move", output),
                  "footer emphasizes the key separately from its action")
            plain = without_styles(output)
            check(b"? help" in plain and b"q quit" in plain,
                  "80-column log shows help and quit")
            session.quit()
        finally:
            session.close()

    session = PtySession([], repo, cols=20)
    try:
        session.drain()
        session.output = b""
        session.send("d")
        check(session.read_until("Day grouping off"), "narrow footer keeps status")
        session.drain()
        check(b"?" not in without_styles(session.output).split(b"Day grouping off")[-1],
              "no partial help hint after a transient message")
        session.output = b""
        session.send("/fe")
        session.drain()
        check(b"/fe" in without_styles(session.output) and b"cancel" not in session.output,
              "narrow footer prioritizes search input over shortcuts")
        session.send("\x1b")
        session.quit()
    finally:
        session.close()


def test_help_clicks(repo):
    # At 60 columns the help modal clips some long lines, but the click
    # descriptions must fit completely so they stay readable when narrow.
    cases = {
        "log": (
            [
                "Mouse wheel",
                "Scroll",
                "Click a commit",
                "Select and open the inspector",
            ],
            ["click selects a commit"],
        ),
        "status": (
            [
                "Mouse wheel",
                "Scroll",
                "Click a group header",
                "Collapse / expand the group",
                "Click a file",
                "Select the entry",
            ],
            ["click selects a row"],
        ),
    }
    for view, (expected, outdated) in cases.items():
        session = PtySession([view], repo, cols=60, lines=24)
        try:
            check(session.read_until("Branch main"),
                  "%s view loads for help wording" % view)
            session.drain(0.2)
            session.send("?")
            session.drain(0.5)
            plain = without_styles(repaint_screen(session))
            for text in expected:
                # Shortcut and action appear in full (not clipped with an
                # ellipsis) even at 60 columns; ncurses may move the cursor
                # between the key column and the description.
                check(text.encode() in plain,
                      "%s help shows %r in full at 60 columns" % (view, text))
            for old in outdated:
                check(old.encode() not in plain,
                      "%s help drops outdated wording %r" % (view, old))
            rc = session.quit()
            check(rc == 0, "%s help wording session exits cleanly" % view)
        finally:
            session.close()


def test_day_grouping(repo):
    # Fixture timestamps are author == committer; newest HEAD commit is
    # "add src/code.txt" at 1700000000 + 18900.
    newest_date = local_date(1700000000 + 18900)

    # At 42 columns help only fits after the transient message, so
    # ncurses must emit it instead of reusing the normal footer suffix.
    session = PtySession([], repo, cols=42)
    try:
        check(session.read_until("merge feature branch"),
              "grouping view loads")
        session.drain(0.6)
        check(newest_date.encode() in session.output,
              "day grouping is on by default")
        session.output = b""
        session.send("d")
        chunk = session.drain(0.7)
        check(b"Day grouping off" in chunk and DATE_RE.search(chunk) is None,
              "d hides date headers")
        check(b"? help" in without_styles(chunk),
              "footer keeps hints beside transient status")
        session.output = b""
        session.send("d")
        check(session.read_until(newest_date),
              "d restores the local-date header")
        session.drain(0.4)
        check(session.proc.poll() is None,
              "selection/navigation survive grouping toggles")
        session.send("j")
        session.drain()
        rc = session.quit()
        check(rc == 0, "grouping session exits cleanly")
    finally:
        session.close()

    # Explicit opt-out starts without headers and keeps the d toggle.
    session = PtySession(["log", "--no-group-by-day", "HEAD"], repo)
    try:
        check(session.read_until("add src/code.txt"),
              "--no-group-by-day loads")
        session.drain(0.6)
        check(DATE_RE.search(session.output) is None,
              "--no-group-by-day starts without date headers")
        session.output = b""
        session.send("d")
        check(session.read_until(newest_date),
              "d enables headers after --no-group-by-day")
        session.drain(0.4)
        check(b"Day grouping on" in session.output,
              "d reports grouping on after --no-group-by-day")
        session.output = b""
        session.send("d")
        chunk = session.drain(0.7)
        check(DATE_RE.search(chunk) is None,
              "d hides headers again after --no-group-by-day")
        rc = session.quit()
        check(rc == 0, "--no-group-by-day session exits cleanly")
    finally:
        session.close()

    # CLI flag, and combined with graph mode.
    for args in (["log", "--group-by-day", "HEAD"],
                 ["log", "--group-by-day", "--graph", "HEAD"]):
        session = PtySession(args, repo)
        try:
            check(session.read_until(newest_date),
                  "--group-by-day shows headers (%s)" % args)
            weekday = time.strftime("%A", time.localtime(1700000000 + 18900))
            check(weekday.encode() in session.output,
                  "historical day headers include the weekday")
            if "--graph" in args:
                session.drain(0.5)
                check(b"*" in session.output
                      or b"\xe2\x97\x8f" in session.output,
                      "graph still drawn with day grouping")
            session.quit()
        finally:
            session.close()

    # Headers use the committer date, not the author date: add a commit
    # whose author date is in 2001 but committer date is now.
    committer_ts = int(time.time())
    author_ts = 978307200  # 2001-01-01 UTC
    git(
        repo,
        "commit",
        "-q",
        "--allow-empty",
        "-m",
        "author old committer new",
        env_extra={
            "GIT_AUTHOR_DATE": "%d +0000" % author_ts,
            "GIT_COMMITTER_DATE": "%d +0000" % committer_ts,
        },
    )
    # Ghostty advertises REP, which can swallow repeated Unicode glyphs
    # on macOS. Exercise it when the terminal description is installed.
    if (sys.platform == "darwin" and shutil.which("infocmp") and
            subprocess.run(["infocmp", "xterm-ghostty"],
                           stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL).returncode == 0):
        session = PtySession(["log", "HEAD"], repo, cols=150, lines=10,
                             env_extra={"TERM": "xterm-ghostty"})
        try:
            check(session.read_until("author old committer new"),
                  "Ghostty log loads with grouping")
            check(session.read_until("─" * 124),
                  "Ghostty draws the full Today rule up to the scrollbar gap")
            session.quit()
        finally:
            session.close()

    session = PtySession(["log", "HEAD"], repo, lines=5)
    try:
        check(session.read_until(local_date(committer_ts)),
              "header uses committer local date")
        check(b"Today" in session.output,
              "today's header carries the Today label")
        session.drain(0.4)
        check("─".encode("utf-8") in session.output,
              "day header rule is drawn")
        session.drain(0.6)
        check(local_date(author_ts).encode() not in session.output,
              "header does not use author local date")
        for down, up in (("j", "k"), ("j", "\x1b[H"),
                         ("\x1b[<65;5;2M", "\x1b[<64;5;2M")):
            session.output = b""
            session.send(down)
            check(session.read_until("add src/code.txt"),
                  "scrolling down reveals the previous day's commit")
            session.drain(0.1)
            session.output = b""
            session.send(up)
            check(session.read_until("Today"),
                  "returning to the top restores Today with %r" % up)
            session.drain(0.1)
        session.output = b""
        session.resize(16, 10)
        check(session.read_until(local_date(committer_ts)) and
              b"Today" not in session.output,
              "narrow headers prioritize the full date over the day label")
        session.quit()
    finally:
        session.close()


def make_status_repo(path):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    files = {
        ".gitignore": "ignored.log\n",
        "staged_mod.txt": "base\n",
        "unstaged_mod.txt": "base\n",
        "both.txt": "base\n",
        "staged_del.txt": "base\n",
        "deleted_unstaged.txt": "base\n",
        "oldname.txt": "base\n",
        "conflict.txt": "base\n",
    }
    for name, content in files.items():
        with open(os.path.join(path, name), "w") as handle:
            handle.write(content)
    git(path, "add", ".")
    git(path, "commit", "-q", "-m", "base")
    # Merge conflict first, while the tree is clean (git merge refuses to
    # start with unrelated staged changes in the index).
    git(path, "checkout", "-q", "-b", "side")
    with open(os.path.join(path, "conflict.txt"), "w") as handle:
        handle.write("side\n")
    git(path, "commit", "-q", "-am", "side change")
    git(path, "checkout", "-q", "main")
    with open(os.path.join(path, "conflict.txt"), "w") as handle:
        handle.write("main\n")
    git(path, "commit", "-q", "-am", "main change")
    git(path, "merge", "side", check_rc=False)  # expected conflict
    # Staged modification, then a further unstaged modification (MM).
    with open(os.path.join(path, "staged_mod.txt"), "a") as handle:
        handle.write("staged\n")
    git(path, "add", "staged_mod.txt")
    with open(os.path.join(path, "both.txt"), "a") as handle:
        handle.write("both-staged-marker\n")
    git(path, "add", "both.txt")
    with open(os.path.join(path, "both.txt"), "a") as handle:
        handle.write("both-unstaged-marker\n")
    # Unstaged modification, staged addition, staged deletion,
    # unstaged deletion, staged rename.
    with open(os.path.join(path, "unstaged_mod.txt"), "a") as handle:
        handle.write("unstaged\n")
    with open(os.path.join(path, "staged_new.txt"), "w") as handle:
        handle.write("new\n")
    git(path, "add", "staged_new.txt")
    git(path, "rm", "-q", "staged_del.txt")
    os.remove(os.path.join(path, "deleted_unstaged.txt"))
    git(path, "mv", "oldname.txt", "newname.txt")
    with open(os.path.join(path, "untracked-ü.txt"), "w") as handle:
        handle.write("untracked preview line\n")
    with open(os.path.join(path, "ignored.log"), "w") as handle:
        handle.write("i\n")
    return path


def test_branch_header(root):
    repo = os.path.join(root, "branch-header")
    os.mkdir(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    session = PtySession(["log"], repo)
    try:
        check(session.read_until("No commits yet on main"), "unborn branch in log")
        session.quit()
    finally:
        session.close()

    commit(repo, "fixture", 1700000000)
    for view in ("log", "status", "diff"):
        session = PtySession([view], repo)
        try:
            check(session.read_until("Branch main"), view + " shares branch header")
            session.drain(0.2)
            check(session.output.count(b"Branch main") == 1, view + " has one header")
            session.quit()
        finally:
            session.close()

    git(repo, "checkout", "-q", "--detach")
    oid = git(repo, "rev-parse", "HEAD").stdout.decode().strip()
    session = PtySession(["diff"], repo)
    try:
        check(session.read_until("Detached HEAD at " + oid[:12]), "detached diff header")
        session.send("2")
        check(session.read_until("Working tree clean"), "cache detached status")
        session.output = b""
        session.send("3")
        check(session.read_until("No changes"), "return to diff before refresh")
        git(repo, "checkout", "-q", "-b", "feature/日本語-long-name")
        session.send("r")
        check(session.read_until("Branch feature/日本語"), "refresh reads new branch")
        session.output = b""
        session.send("2")
        check(session.read_until("Working tree clean") and b"Detached HEAD" not in session.output,
              "returning to status preserves the refreshed branch")
        session.quit()
    finally:
        session.close()

    session = PtySession(["log"], repo, cols=20, lines=5)
    try:
        check(session.read_until("fixture") and b"Branch" not in session.output,
              "small log reclaims the branch row")
        session.resize(20, 10)
        check(session.read_until("Branch feature/日本…"), "resize restores clipped branch")
        session.quit()
    finally:
        session.close()


def test_status(root):
    repo = make_status_repo(os.path.join(root, "status-repo"))
    before = repo_snapshot(repo)
    session = PtySession(["status"], repo)
    try:
        check(session.read_until("Branch main"), "status shows the branch")
        session.drain(0.6)
        out = session.output
        check(b"Conflicted" in out and b"conflict.txt" in out,
              "conflicted group and file are shown")
        check(b"Staged changes" in out and b"staged_new.txt" in out,
              "staged group is shown")
        check(b"newname.txt" in out and b"oldname.txt" in out,
              "staged rename shows source and target")
        check(b"Unstaged changes" in out and b"unstaged_mod.txt" in out,
              "unstaged group is shown")
        check(out.count(b"both.txt") >= 2,
              "file with staged+unstaged changes appears in both groups")
        check(b"Untracked files" in out and "untracked-ü.txt".encode() in out,
              "untracked group is shown")
        check(b"ignored.log" not in out, "ignored files are excluded")
        # Mouse wheel and click. Screen rows (1-based SGR coords):
        # y=1 branch, y=2 conflicted header, y=3 its entry,
        # y=4 staged header, y=5 first staged entry.
        session.send("\x1b[<65;10;5M")
        session.drain(0.4)
        session.send("\x1b[<64;10;5M")
        session.drain(0.4)
        session.send("\x1b[<0;5;5M")
        session.drain(0.4)
        check(session.proc.poll() is None, "status mouse input is handled")
        # Enter on a staged file opens the staged diff for it (here the
        # rename entry reached after the mouse click + j).
        session.send("j")
        session.drain()
        session.send("\r")
        check(session.read_until("rename from oldname.txt"),
              "Enter on a staged entry opens its diff")
        session.output = b""
        session.send("2")
        check(session.read_until("Conflicted"),
              "2 returns from diff to status")
        # Collapse/expand the first (conflicted) group with Home + Enter.
        session.send("\x1b[H")
        session.drain()
        session.output = b""
        session.send("\r")
        session.drain(0.7)
        check(b"conflict.txt" not in session.output,
              "Enter on a group header collapses it")
        session.send("\r")
        check(session.read_until("conflict.txt"),
              "Enter again expands the group")
        # Search loaded status paths.
        session.output = b""
        session.send("/staged_new\r")
        check(session.read_until("1 match"), "status search reports matches")
        session.send("\x1b")
        check(session.read_until("cleared"), "Esc clears status search")
        rc = session.quit()
        check(rc == 0, "status session exits cleanly")
    finally:
        session.close()
    check(repo_snapshot(repo) == before,
          "status view is read-only (index/refs/config/files unchanged)")

    # Refresh picks up external changes; 1/2 switch views both ways.
    session = PtySession(["status"], repo)
    try:
        check(session.read_until("Branch main"), "second status session loads")
        with open(os.path.join(repo, "after-refresh-status.txt"), "w") as h:
            h.write("x\n")
        session.output = b""
        session.send("r")
        check(session.read_until("after-refresh-status.txt"),
              "r refreshes status from local Git state")
        session.output = b""
        session.send("1")
        check(session.read_until("main change"),
              "1 switches from status to the log view")
        session.output = b""
        session.send("2")
        check(session.read_until("Conflicted"),
              "2 switches back to the status view")
        rc = session.quit()
        check(rc == 0, "view-switch session exits cleanly")
    finally:
        session.close()


def test_status_upstream_and_states(root):
    # Upstream ahead/behind via a local clone.
    base = os.path.join(root, "upstream")
    src = os.path.join(base, "src")
    clone = os.path.join(base, "clone")
    os.makedirs(src)
    git(src, "init", "-q", "-b", "main", ".")
    with open(os.path.join(src, "f.txt"), "w") as h:
        h.write("1\n")
    git(src, "add", ".")
    git(src, "commit", "-q", "-m", "one")
    subprocess.run(["git", "clone", "-q", src, clone], check=True,
                   capture_output=True, timeout=30)
    with open(os.path.join(src, "f.txt"), "a") as h:
        h.write("2\n")
    git(src, "commit", "-q", "-am", "two")
    with open(os.path.join(clone, "f.txt"), "a") as h:
        h.write("local\n")
    git(clone, "commit", "-q", "-am", "local one")
    git(clone, "fetch", "-q", "origin")
    session = PtySession(["status"], clone)
    try:
        check(session.read_until("ahead 1"), "status shows ahead count")
        check(session.read_until("behind 1"), "status shows behind count")
        check(session.read_until("origin/main"), "status shows upstream")
        session.quit()
    finally:
        session.close()

    # Clean repository.
    clean = make_repo(os.path.join(root, "clean-repo"))
    session = PtySession(["status"], clean)
    try:
        check(session.read_until("Working tree clean"),
              "clean tree shows a clean state")
        session.quit()
    finally:
        session.close()

    # Detached HEAD.
    detached = os.path.join(root, "detached-repo")
    os.makedirs(detached)
    git(detached, "init", "-q", "-b", "main", ".")
    with open(os.path.join(detached, "f.txt"), "w") as h:
        h.write("x\n")
    git(detached, "add", ".")
    git(detached, "commit", "-q", "-m", "one")
    git(detached, "checkout", "-q", "--detach", "HEAD")
    session = PtySession(["status"], detached)
    try:
        check(session.read_until("Detached HEAD"),
              "detached HEAD is shown in status")
        session.quit()
    finally:
        session.close()

    # Unborn repository with an untracked file.
    unborn = os.path.join(root, "unborn-repo")
    os.makedirs(unborn)
    git(unborn, "init", "-q", "-b", "main", ".")
    with open(os.path.join(unborn, "only-untracked.txt"), "w") as h:
        h.write("x\n")
    session = PtySession(["status"], unborn)
    try:
        check(session.read_until("No commits yet on main"),
              "unborn HEAD is shown in status")
        check(session.read_until("only-untracked.txt"),
              "unborn repo lists untracked files")
        rc = session.quit()
        check(rc == 0, "unborn status exits cleanly")
    finally:
        session.close()


def make_diff_repo(path):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    code_lines = ["const v%d = %d;" % (i, i) for i in range(30)]
    with open(os.path.join(path, "code.ts"), "w") as h:
        h.write("\n".join(code_lines) + "\n")
    with open(os.path.join(path, "mod.txt"), "w") as h:
        h.write("a\nb\nc\nd\ne\nf\ng\n")
    with open(os.path.join(path, "bin.dat"), "wb") as h:
        h.write(b"\x00\x01\x02")
    with open(os.path.join(path, "oldname.txt"), "w") as h:
        h.write("r1\nr2\nr3\n")
    with open(os.path.join(path, "del.txt"), "w") as h:
        h.write("to delete\n")
    with open(os.path.join(path, "nonl.txt"), "w") as h:
        h.write("one\ntwo")  # no trailing newline
    with open(os.path.join(path, "longline.txt"), "w") as h:
        h.write("short\n")
    with open(os.path.join(path, "range.txt"), "w") as h:
        h.write("range base\n")
    with open(os.path.join(path, "stage_mod.txt"), "w") as h:
        h.write("base\n")
    with open(os.path.join(path, ".gitignore"), "w") as h:
        h.write("ignored.log\n")
    os.makedirs(os.path.join(path, "sub"))
    with open(os.path.join(path, "sub", "nested.txt"), "w") as h:
        h.write("nested base\n")
    git(path, "add", ".")
    git(path, "commit", "-q", "-m", "base")
    git(path, "checkout", "-q", "-b", "feature")
    with open(os.path.join(path, "range.txt"), "a") as h:
        h.write("feature\n")
    git(path, "commit", "-q", "-am", "feature change")
    git(path, "checkout", "-q", "main")
    # Unstaged changes.
    code_lines[2] = "const changed = true; // note"
    code_lines[25] = '"a string literal";'
    with open(os.path.join(path, "code.ts"), "w") as h:
        h.write("\n".join(code_lines) + "\n")
    with open(os.path.join(path, "mod.txt"), "a") as h:
        h.write("extra mod line\n")
    with open(os.path.join(path, "bin.dat"), "ab") as h:
        h.write(b"\x03")
    os.remove(os.path.join(path, "del.txt"))
    with open(os.path.join(path, "nonl.txt"), "w") as h:
        h.write("one\ntwo changed")  # still no trailing newline
    with open(os.path.join(path, "longline.txt"), "w") as h:
        h.write("x" * 200 + " ENDMARKER\n")
    with open(os.path.join(path, "sub", "nested.txt"), "w") as h:
        h.write("nested changed\n")
    # Staged changes.
    with open(os.path.join(path, "stage_mod.txt"), "a") as h:
        h.write("staged change\n")
    git(path, "add", "stage_mod.txt")
    git(path, "mv", "oldname.txt", "newname.txt")
    with open(os.path.join(path, "untracked.txt"), "w") as h:
        h.write("brand new file\n")
    with open(os.path.join(path, "ignored.log"), "w") as h:
        h.write("ignored\n")
    return path


def test_diff(root):
    repo = make_diff_repo(os.path.join(root, "diff-repo"))
    before = repo_snapshot(repo)

    # Default unstaged diff at 100 cols: sidebar + unified, highlighting on.
    session = PtySession(["diff"], repo, cols=100, lines=24)
    try:
        check(session.read_until("Files (8)"),
              "diff file list loads (unstaged scope)")
        check(session.read_until("Binary files"),
              "binary file shows binary patch metadata")
        session.drain(0.5)
        check(b"+2" in session.output, "numstat counts shown in file list")
        check(b"+6" in session.output and b"-6" in session.output,
              "file-list title shows total added/deleted lines")
        check(b"[Files]" in session.output,
              "footer initially shows the file-list focus")
        check(b"Root (8)" in session.output and b"sub (1)" in session.output
              and b"nested.txt" in session.output and b"sub/" not in session.output,
              "tree headers replace repeated directory prefixes")
        check(b"+0" not in session.output and b"-0" not in session.output,
              "file list hides zero counts")
        check("▎".encode() in session.output and "│".encode() in session.output,
              "file selection marker and sidebar divider are visible")
        session.send("j")  # bin.dat -> code.ts
        check(session.read_until("changed"),
              "selecting a file loads only its patch")
        session.drain(0.4)
        check(b"48;5;28m" in session.output and b"-1,6" in session.output
              and b"+1,6" in session.output and b"@@" in session.output,
              "hunk band preserves both ranges and delimiters")
        check(b"diff --git" not in session.output,
              "standard diff header lines are not rendered")
        check(b"\x1b[35m" in session.output,
              "syntax highlighting colors keywords by default")
        check(any(m in session.output
                  for m in (b"100m", b"101m", b"42m", b"41m", b"48;")),
              "added/deleted lines have tinted backgrounds")
        session.output = b""
        session.send("\t")  # focus the diff pane
        session.drain(0.4)
        check(b"ff]" in session.output,
              "footer shows the diff focus after Tab")
        session.send("\x1b[6~")  # PageDown: next hunk
        session.drain(0.5)
        check(session.proc.poll() is None, "hunk navigation is handled")
        session.output = b""
        session.send("H")
        check(session.read_until("Syntax highlighting off"),
              "H toggles highlighting off")
        session.output = b""
        session.send("h")  # lowercase alias for the highlight toggle
        session.drain(0.6)
        check(b"\x1b[35m" in session.output,
              "h/H toggles highlighting back on")
        session.output = b""
        session.send("s")
        # (ncurses may not rewrite the leading "S" of the footer status.)
        check(session.read_until("ide-by-side diff"),
              "s toggles side-by-side layout")
        check(session.read_until("v2 ="),
              "side-by-side shows the old line beside the new one")
        check(any(m in session.output
                  for m in (b"100m", b"101m", b"42m", b"41m", b"48;")),
              "side-by-side cells keep the tinted backgrounds")
        session.output = b""
        session.send("2")
        check(session.read_until("Unstaged changes"), "2 switches to status")
        session.output = b""
        session.send("3")
        check(session.read_until("changed"),
              "3 switches back to the retained diff view")
        session.output = b""
        session.send("t")
        session.drain(0.6)
        check(b"Files (" not in session.output,
              "t hides the file list pane")
        session.resize(160, 40)
        session.drain(0.5)
        check(session.proc.poll() is None, "diff survives growing wider")
        session.resize(40, 10)
        session.drain(0.5)
        check(session.proc.poll() is None, "diff survives a narrow terminal")
        session.resize(100, 24)
        session.drain(0.4)
        rc = session.quit()
        check(rc == 0, "diff session exits cleanly")
        check(repo_snapshot(repo) == before,
              "diff view is read-only (index/refs/config/files unchanged)")
    finally:
        session.close()

    # Staged scope at 160 cols: side-by-side by default, rename patch.
    session = PtySession(["diff", "--staged"], repo, cols=160, lines=24)
    try:
        check(session.read_until("rename from oldname.txt"),
              "staged rename patch shows rename headers")
        check(session.read_until("rename to newname.txt"),
              "staged rename patch shows the target")
        session.output = b""
        session.send("j")  # newname.txt -> stage_mod.txt
        check(session.read_until("staged change"),
              "staged file patch loads on selection")
        session.drain(0.4)
        check(b"base" in session.output,
              "side-by-side shows old and new lines together")
        check(b"48;5;29m" in session.output,
              "side-by-side shades the missing side of an insertion")
        rc = session.quit()
        check(rc == 0, "staged diff session exits cleanly")
    finally:
        session.close()

    # Revision scopes and pathspec.
    for args, needle, label in [
        (["diff", "HEAD"], "stage_mod.txt", "diff HEAD includes staged file"),
        (["diff", "--cached", "HEAD"], "newname.txt",
         "diff --cached HEAD shows staged rename"),
        (["diff", "main...feature"], "range.txt", "three-dot range works"),
        (["diff", "main", "feature"], "range.txt", "two-endpoint diff works"),
    ]:
        session = PtySession(args, repo)
        try:
            check(session.read_until(needle), label)
            session.quit()
        finally:
            session.close()

    session = PtySession(["diff", "--", "code.ts"], repo)
    try:
        check(session.read_until("Files (1)"),
              "pathspec restricts the diff file list")
        check(session.read_until("changed"),
              "pathspec diff loads the matching patch")
        session.quit()
    finally:
        session.close()

    session = PtySession(["diff", "--", "no-such-path"], repo)
    try:
        check(session.read_until("No changes"),
              "empty diff scope shows a no-changes state")
        session.quit()
    finally:
        session.close()

    session = PtySession(["diff", "--", "nonl.txt"], repo)
    try:
        check(session.read_until("No newline at end of file"),
              "no-newline marker is shown")
        session.quit()
    finally:
        session.close()

    session = PtySession(["diff", "--", "nonl.txt"], repo, cols=160)
    try:
        check(session.read_until("changed") and
              b"two changed" in re.sub(rb"\x1b(?:\(B|\[[0-9;]*m)", b"", session.output),
              "side-by-side keeps additions after a no-newline marker")
        check(b"No newline at end of file" in session.output,
              "side-by-side annotates the old line")
        session.output = b""
        session.send("/changed\r")
        check(session.read_until("1 match(es)"),
              "first diff search can match only patch text")
        session.quit()
    finally:
        session.close()

    # Untracked files are included by default in the unstaged diff.
    session = PtySession(["diff"], repo)
    try:
        check(session.read_until("Files (8)"),
              "untracked files are listed in the unstaged list by default")
        session.drain(0.5)
        check(b"ignored.log" not in session.output,
              "untracked inclusion excludes ignored files")
        session.output = b""
        session.send("G")  # last entry after merge-sort: untracked.txt
        check(session.read_until("brand new file"),
              "untracked entry loads as an added-file patch")
        check(any(m in session.output
                  for m in (b"100m", b"101m", b"42m", b"41m", b"48;")),
              "untracked addition uses the add tint")
        session.quit()
    finally:
        session.close()

    # --no-untracked opts out for the unstaged diff only.
    session = PtySession(["diff", "--no-untracked"], repo)
    try:
        check(session.read_until("Files (7)"),
              "--no-untracked excludes untracked files from the unstaged list")
        session.drain(0.5)
        check(b"untracked.txt" not in session.output,
              "--no-untracked hides untracked entries")
        session.output = b""
        session.send("G")
        check(session.read_until("nested changed", plain=True),
              "--no-untracked keeps the tracked sub file as the last entry")
        session.quit()
    finally:
        session.close()

    # Highlighting disabled from the CLI.
    session = PtySession(["diff", "--no-highlight"], repo)
    try:
        check(session.read_until("Files (8)"), "no-highlight session loads")
        session.output = b""
        session.send("j")
        session.drain(0.8)
        check(session.read_until("changed"),
              "patch loads with highlighting disabled")
        check(b"\x1b[35m" not in session.output,
              "no keyword colors with --no-highlight")
        session.quit()
    finally:
        session.close()

    # Horizontal scrolling reveals the clipped tail of a long line.
    session = PtySession(["diff", "--", "longline.txt"], repo, cols=80)
    try:
        check(session.read_until("Files (1)"), "long-line session loads")
        session.drain(0.6)
        check(b"ENDMARKER" not in session.output,
              "long line tail is clipped initially")
        session.send("\x1b[C" * 60)  # Right arrow x60 = 240 cells
        check(session.read_until("ENDMARKER"),
              "Right arrow scrolls the line horizontally")
        session.output = b""
        session.send("\x1b[D" * 60)  # Left arrow x60, back to the start
        session.drain(0.8)
        session.output = b""
        session.send("\t")  # focus the diff pane
        session.send("j")  # scroll one line: forces a redraw of the long line
        session.drain(0.6)
        check(b"ENDMARKER" not in session.output,
              "Left arrow scrolls back to the line start")
        session.quit()
    finally:
        session.close()


def test_log_header_position(repo):
    # -n 3 loads only 3 commits of the repository's longer history: the
    # header must show the position among loaded commits, not imply the
    # total history size.
    total = int(git(repo, "rev-list", "--all", "--count").stdout.decode().strip())
    check(total > 3, "log header fixture has history beyond the loaded page")
    session = PtySession(["log", "-n", "3"], repo, cols=80, lines=24)
    try:
        check(session.read_until("Branch main"), "log position header loads")
        session.drain(0.3)
        plain = without_styles(repaint_screen(session))
        check(b"Branch main \xc2\xb7 1/3 loaded" in plain,
              "log header shows position among loaded commits")
        check(("1/%d" % total).encode() not in plain,
              "log header does not present loaded count as total history")
        session.send("j")
        session.drain(0.3)
        plain = without_styles(repaint_screen(session))
        check(b"Branch main \xc2\xb7 2/3 loaded" in plain,
              "log header position follows the selection")
        session.resize(20, 24)
        session.drain(0.4)
        plain = without_styles(repaint_screen(session))
        check(b"Branch main" in plain and b"/3 loaded" not in plain,
              "narrow log header drops the position before the branch")
        session.resize(80, 24)
        session.drain(0.4)
        plain = without_styles(repaint_screen(session))
        check(b"Branch main \xc2\xb7 2/3 loaded" in plain,
              "resize restores the log position header")
        rc = session.quit()
        check(rc == 0, "log position session exits cleanly")
    finally:
        session.close()


def test_diff_header_hidden_sidebar(root):
    repo = make_diff_repo(os.path.join(root, "diff-header-repo"))
    session = PtySession(["diff"], repo, cols=100, lines=24)
    try:
        check(session.read_until("Files (8)"), "context header diff loads")
        check(session.read_until("Binary files"), "bin.dat patch loads")
        session.drain(0.2)
        session.send("j")  # bin.dat -> code.ts
        check(session.read_until("changed"), "code.ts selected for header test")
        session.drain(0.3)
        session.send("t")
        session.drain(0.4)
        full = (b"Branch main \xc2\xb7 code.ts \xc2\xb7 2/8 "
                b"\xc2\xb7 +2 -2 \xc2\xb7 unified")
        plain = without_styles(repaint_screen(session))
        check(full in plain,
              "hidden sidebar header shows path, position, counts and layout")
        check(b"Files (" not in plain, "t hides the file-list sidebar")

        session.send("/code")
        session.drain(0.3)
        plain = without_styles(repaint_screen(session))
        check(b"/code (loaded diff)" in plain,
              "search prompt keeps footer precedence beside the header context")
        check(b"Branch main \xc2\xb7 code.ts" in plain,
              "hidden-sidebar path stays visible while editing search")
        session.send("\x1b")
        session.drain(0.3)

        session.resize(40, 24)
        session.drain(0.4)
        plain = without_styles(repaint_screen(session))
        check(b"Branch main \xc2\xb7 code.ts \xc2\xb7 2/8 \xc2\xb7 +2 -2" in plain
              and b"unified" not in plain,
              "narrow header keeps path/position/counts and drops layout")
        session.resize(24, 24)
        session.drain(0.4)
        plain = without_styles(repaint_screen(session))
        check(b"Branch main \xc2\xb7 code.ts" in plain
              and b"2/8" not in plain and b"+2 -2" not in plain
              and b"unified" not in plain,
              "very narrow header keeps the path over lower-priority fields")
        session.resize(20, 24)
        session.drain(0.4)
        plain = without_styles(repaint_screen(session))
        check("Branch main · …de.ts".encode() in plain
              and b"code.ts" not in plain,
              "truncated header path keeps its tail visible")

        session.resize(160, 24)
        session.drain(0.5)
        plain = without_styles(repaint_screen(session))
        check(b"Branch main \xc2\xb7 code.ts \xc2\xb7 2/8 \xc2\xb7 +2 -2 "
              b"\xc2\xb7 side-by-side" in plain,
              "resize while hidden updates the layout field")
        session.send("s")
        session.drain(0.4)
        plain = without_styles(repaint_screen(session))
        check(full in plain, "layout toggle while hidden updates the header")

        session.resize(100, 24)
        session.drain(0.4)
        session.send("t")
        session.drain(0.4)
        plain = without_styles(repaint_screen(session))
        check(b"Files (8)" in plain and b"2/8" not in plain
              and b"unified" not in plain,
              "showing the sidebar returns to the branch-only header")
        session.send("t")
        session.drain(0.4)
        plain = without_styles(repaint_screen(session))
        check(full in plain, "hiding the sidebar restores the context header")
        rc = session.quit()
        check(rc == 0, "hidden-sidebar header session exits cleanly")
    finally:
        session.close()

    # Errors keep the full footer row while the header context stays visible.
    env, state = make_fake_git_shim(root, "header-error")
    session = PtySession(["diff"], repo, cols=100, lines=24, env_extra=env)
    try:
        check(session.read_until("Files (8)"), "header error session loads")
        session.drain(0.2)
        session.send("j")
        check(session.read_until("changed"), "header code.ts error selection")
        session.drain(0.2)
        session.send("t")
        session.drain(0.3)
        open(os.path.join(state, "fail-name-status"), "w").close()
        session.send("r")
        check(session.read_until("fake name-status failure"),
              "refresh failure surfaces with the sidebar hidden")
        plain = without_styles(repaint_screen(session))
        check(b"fake name-status failure" in plain
              and b"Branch main \xc2\xb7 code.ts \xc2\xb7 2/8" in plain,
              "error footer keeps precedence without hiding header context")
        check(b"? help" not in plain and b"j/k move" not in plain,
              "error footer replaces the normal shortcut hints")
        rc = session.quit()
        check(rc == 0, "header error session exits cleanly")
    finally:
        session.close()


def test_patch_redraw(root):
    repo = os.path.join(root, "patch-redraw")
    directory = "nested-" + "x" * 100
    os.makedirs(os.path.join(repo, directory))
    git(repo, "init", "-q", "-b", "main", ".")
    path = os.path.join(repo, directory, "sample.txt")
    with open(path, "w") as handle:
        handle.write("start\n")
    git(repo, "add", ".")
    # Distinct text forces ncurses to emit each marker even on partial redraws.
    markers = {7: "wheel-back", 15: "page-forward", 58: "near-end"}
    with open(path, "a") as handle:
        for i in range(60):
            handle.write(markers.get(i, "entry-%02d" % i) + "\n")

    for cols, layout in [(100, "unified"), (160, "side-by-side")]:
        trace = os.path.join(root, layout + ".trace")
        session = PtySession(["diff"], repo, cols=cols, lines=12,
                             env_extra={"GIT_TRACE": trace})
        try:
            check(session.read_until("sample.txt") and session.read_until("entry-00"),
                  layout + " keeps the basename of a long path visible")
            before = os.path.getsize(trace)
            session.output = b""
            session.send("\x1b[<0;70;4M\x1b[<0;70;4m")
            session.send(" ")
            check(session.read_until("page-forward"), layout + " click focuses patch for paging")
            session.output = b""
            session.send("\x1b[<64;70;4M")
            check(session.read_until("wheel-back"), layout + " wheel scrolls back three rows")
            session.output = b""
            session.send("/entry-59\r")
            check(session.read_until("1 match") and session.read_until("near-end"),
                  layout + " search reveals the end of the patch")
            session.output = b""
            session.resize(cols + 8, 15)
            check(session.read_until("near-end"), layout + " keeps the match in view on resize")
            session.quit()
            check(before > 0 and os.path.getsize(trace) == before,
                  layout + " redraws the loaded patch without more Git commands")
        finally:
            session.close()


def test_long_hunk_viewport(root):
    repo = os.path.join(root, "long-hunk-viewport")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    count = 180
    lines = []
    for i in range(count):
        if i == 0:
            lines.append("int START_VIEW_MARKER = 1;\n")
        elif i == 1:
            lines.append("/* block comment opens\n")
        elif i == 165:
            lines.append("COMMENT_SKIP_MARKER still inside comment;\n")
        elif i == 167:
            lines.append("comment closes */\n")
        elif i == 172:
            lines.append("int END_SEARCH_MARKER = 7;\n")
        elif 1 < i < 167:
            lines.append("comment body %03d;\n" % i)
        else:
            lines.append("int tail_%03d = %03d;\n" % (i, i))
    with open(os.path.join(repo, "sample.c"), "w") as handle:
        handle.write("".join(lines))
    git(repo, "add", "sample.c")
    commit(repo, "long hunk base", 1700000000)
    changed = list(lines)
    for i in range(0, count, 4):
        if 1 < i < 167:
            changed[i] = "comment changed %03d;\n" % i
        elif i == 0:
            changed[i] = "int START_VIEW_MARKER = 2;\n"
        elif i == 172:
            changed[i] = "int END_SEARCH_MARKER = 8;\n"
        elif i > 167:
            changed[i] = "int changed_%03d = %03d;\n" % (i, i)
    with open(os.path.join(repo, "sample.c"), "w") as handle:
        handle.write("".join(changed))

    dim_marker = re.compile(
        rb"\x1b(?:\(B)?\x1b\[(?:0;)?2mCOMMENT_SKIP_MARKER")

    for cols, start_name, toggled_name in (
            (100, "unified", "Side-by-side diff"),
            (160, "side-by-side", "Unified diff")):
        session = PtySession(["diff"], repo, cols=cols, lines=30)
        try:
            check(session.read_until("START_VIEW_MARKER"),
                  "long hunk loads (%s)" % start_name)
            session.drain(0.3)
            session.send("\t")  # focus the patch pane
            session.drain(0.1)
            session.output = b""
            session.send("G")
            check(session.read_until("COMMENT_SKIP_MARKER", timeout=6),
                  "long hunk end shows the multiline comment marker (%s)"
                  % start_name)
            session.drain(0.2)
            raw = session.output
            check(dim_marker.search(raw) is not None,
                  "multiline comment keeps its dim color after checkpoints"
                  " (%s)" % start_name)

            session.output = b""
            session.send("/END_SEARCH_MARKER\r")
            check(session.read_until("2 match(es)", timeout=6),
                  "long hunk search reports two matches (%s)" % start_name)
            session.drain(0.2)
            plain = repaint_screen(session)
            check(b"END_SEARCH_MARKER" in plain,
                  "long hunk search jumps to its match (%s)" % start_name)

            session.output = b""
            session.resize(cols + 8, 32)
            check(session.read_until("END_SEARCH_MARKER", timeout=6),
                  "long hunk resize keeps the match visible (%s)"
                  % start_name)
            session.drain(0.2)

            session.output = b""
            session.send("s")
            session.drain(0.4)
            plain = repaint_screen(session)
            check(toggled_name.encode() in plain,
                  "s toggles layout (%s to %s)"
                  % (start_name, toggled_name))
            check(b"START_VIEW_MARKER" in plain,
                  "toggled layout resumes at the patch start (%s)"
                  % toggled_name)
            session.output = b""
            session.send("G")
            check(session.read_until("COMMENT_SKIP_MARKER", timeout=6),
                  "toggled layout shows the comment marker at the end (%s)"
                  % toggled_name)
            session.drain(0.2)
            check(dim_marker.search(session.output) is not None,
                  "multiline comment keeps its dim color after layout toggle"
                  " (%s)" % toggled_name)
            rc = session.quit()
            check(rc == 0,
                  "long hunk session exits cleanly (%s)" % start_name)
        finally:
            session.close()


def test_resize_layout(root):
    repo = make_diff_repo(os.path.join(root, "resize-repo"))
    session = PtySession(["diff", "--", "code.ts"], repo, cols=100, lines=24)
    try:
        check(session.read_until("changed"), "resize session loads at 100 cols")
        session.output = b""
        # Three increments move the divider from column 25 to 37.
        session.send("+++")
        session.drain(0.4)
        session.output = b""
        session.send("\x1b[<0;38;2M\x1b[<0;38;2m")
        check(session.read_until("ff]"),
              "column 38 focuses the patch after widening the sidebar")
        session.output = b""
        session.send("\x1b[<0;36;2M\x1b[<0;36;2m")
        check(session.read_until("iles]"),
              "column 36 focuses the widened file list")
        session.output = b""
        session.resize(160, 24)
        session.drain(1.0)
        session.send("s")  # SBS (auto at 160) -> toggle to unified
        check(session.read_until("Unified diff"),
              "growing to 160 cols switches the layout to side-by-side")
        session.output = b""
        session.resize(60, 24)
        session.drain(0.8)
        session.output = b""
        session.send("\t")  # show the tree (auto-hidden below 80 cols)
        check(session.read_until("Files ("),
              "shrinking below 80 cols hides the tree in one-pane mode")
        rc = session.quit()
        check(rc == 0, "resize session exits cleanly")
    finally:
        session.close()


def test_status_to_diff(root):
    repo = make_status_repo(os.path.join(root, "status-to-diff-repo"))
    session = PtySession(["status"], repo)
    try:
        check(session.read_until("Branch main"), "status-to-diff loads")
        session.send("jjj")  # conflict entry, staged header, staged both.txt
        session.drain(0.4)
        session.send("\r")
        check(session.read_until("both-staged-marker"),
              "staged entry opens the staged diff")
        session.output = b""
        session.send("2")
        check(session.read_until("Conflicted"), "back to status (staged)")
        session.send("jjjjjj")  # -> unstaged both.txt entry
        session.drain(0.4)
        session.send("\r")
        check(session.read_until("both-unstaged-marker"),
              "unstaged entry opens the unstaged diff")
        session.output = b""
        session.send("2")
        check(session.read_until("Conflicted"), "back to status (unstaged)")
        session.send("jjjj")  # -> untracked entry
        session.drain(0.4)
        session.send("\r")
        check(session.read_until("untracked preview line"),
              "untracked entry opens as an added file in the diff")
        session.drain(0.4)
        check(b"Untracked file (preview)" not in session.output,
              "untracked diff uses added-file headers, not the preview")
        session.output = b""
        session.send("2")
        check(session.read_until("Conflicted"), "back to status (preview)")
        session.send("\x1b[H")  # Home: first group header
        session.send("j")  # conflicted entry
        session.drain(0.4)
        session.send("\r")
        check(session.read_until("Conflicts stay read-only"),
              "conflicted entry stays read-only with an explanation")
        rc = session.quit()
        check(rc == 0, "status-to-diff session exits cleanly")
    finally:
        session.close()


def make_merge_repo(path):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    with open(os.path.join(path, "a.txt"), "w") as h:
        h.write("base a\n")
    with open(os.path.join(path, "b.txt"), "w") as h:
        h.write("base b\n")
    git(path, "add", ".")
    git(path, "commit", "-q", "-m", "base")
    git(path, "checkout", "-q", "-b", "side")
    with open(os.path.join(path, "b.txt"), "a") as h:
        h.write("side line\n")
    git(path, "commit", "-q", "-am", "side change")
    git(path, "checkout", "-q", "main")
    with open(os.path.join(path, "a.txt"), "a") as h:
        h.write("main line\n")
    git(path, "commit", "-q", "-am", "main change")
    git(path, "merge", "-q", "--no-ff", "side", "-m", "merge side branch")
    return path


def test_inspector(root):
    # Root commit via `show HEAD` on the diff fixture (HEAD == base).
    repo = make_diff_repo(os.path.join(root, "inspector-root-repo"))
    before = repo_snapshot(repo)
    full_hash = git(repo, "rev-parse", "HEAD").stdout.decode().strip()
    clip_env, clip_file = clipboard_shim(root)
    session = PtySession(["show", "HEAD"], repo, cols=100, lines=24,
                         env_extra=clip_env)
    try:
        check(session.read_until("Root commit"),
              "show on a root commit labels the empty-tree diff")
        check(session.read_until("Files ("), "root inspector lists files")
        session.send("\t")  # focus the file list (inspector starts in diff)
        session.drain(0.4)
        session.send("jj")  # .gitignore -> bin.dat -> code.ts (all additions)
        check(session.read_until("v0 ="),
              "root inspector shows added file content")
        # Click the hash (right-aligned, first row) -> isolated clipboard.
        session.output = b""
        session.send("\x1b[<0;95;1M")
        check(session.read_until("Copied"), "clicking the hash copies it")
        check(read_clipboard(clip_file) == full_hash,
              "clicking the hash copies the full hash")
        session.send("m")  # switch to the message view; the key also drops
        session.drain(0.4)  # any toast still on screen
        session.output = b""
        if os.path.exists(clip_file):
            os.unlink(clip_file)
        session.send("y")
        check(session.read_until("Copied"),
              "y copies the hash as the keyboard equivalent")
        check(read_clipboard(clip_file) == full_hash,
              "y copies the full hash")
        # The toast auto-dismisses: the expiry repaint removes its text.
        time.sleep(2.4)
        session.output = b""
        session.drain(0.3)
        check(b"Copied" not in session.output,
              "copy toast auto-dismisses after two seconds")
        # Esc returns to the log (lazy-loaded).
        session.output = b""
        session.send("\x1b")
        check(session.read_until("feature change"),
              "Esc from inspector returns to the log view")
        rc = session.quit()
        check(rc == 0, "root inspector session exits cleanly")
        check(repo_snapshot(repo) == before,
              "inspector is read-only (index/refs/config/files unchanged)")
    finally:
        session.close()

    # No clipboard tool on PATH behaves like a session without a desktop.
    session = PtySession(["show", "HEAD"], repo, cols=100, lines=24,
                         env_extra=clipboardless_env(root))
    try:
        check(session.read_until("Files ("),
              "inspector loads without a clipboard tool")
        session.output = b""
        session.send("y")
        check(session.read_until("Clipboard unavailable"),
              "missing clipboard tools report unavailability")
        rc = session.quit()
        check(rc == 0, "clipboard-unavailable session exits cleanly")
    finally:
        session.close()

    # Unknown revision exits nonzero with a clear message (in a pty).
    session = PtySession(["show", "no-such-revision-xyz"], repo)
    try:
        found = session.read_until("unknown revision", timeout=8)
        rc = session.wait_exit(timeout=5)
        check(found, "show with unknown revision explains the error")
        check(rc not in (0, None), "show with unknown revision exits nonzero")
    finally:
        session.close()

    # Enter in the log opens the inspector; Esc restores log selection.
    log_repo = make_repo(os.path.join(root, "inspector-log-repo"))
    session = PtySession(["log"], log_repo, cols=100, lines=24)
    try:
        check(session.read_until("other branch secret"), "log loads")
        session.send("j")  # -> add src/code.txt
        session.drain(0.5)
        session.output = b""
        session.send("\r")
        check(session.read_until("add src/code.txt"),
              "Enter in log opens the inspector for the selected commit")
        check(session.read_until("Parent "),
              "inspector labels the parent diff")
        session.output = b""
        session.send("\x1b")
        session.drain(0.6)
        check(session.read_until("add src/code.txt"),
              "Esc returns to the log at the same commit")
        session.output = b""
        session.send("k")
        check(session.read_until("other branch secret"),
              "log selection is preserved across the inspector round-trip")
        session.quit()
    finally:
        session.close()

    # Click in the log also opens the inspector.
    session = PtySession(["log"], log_repo, cols=100, lines=24)
    try:
        check(session.read_until("other branch secret"), "log loads again")
        session.output = b""
        session.send("\x1b[<0;5;6M")  # second commit, allowing a day boundary
        session.drain(0.5)
        check(session.read_until("add src/code.txt"),
              "clicking a log commit opens its inspector")
        session.quit()
    finally:
        session.close()

    # Merge commit: diff against the first parent, clearly labeled.
    merge_repo = make_merge_repo(os.path.join(root, "inspector-merge-repo"))
    session = PtySession(["show", "HEAD"], merge_repo, cols=100, lines=24)
    try:
        check(session.read_until("Merge commit"),
              "merge inspector is labeled as a merge")
        check(session.read_until("first parent"),
              "merge inspector states the first-parent diff")
        session.drain(0.6)
        # First parent diff touches only b.txt (the side change).
        check(b"b.txt" in session.output,
              "merge inspector lists the side-branch file")
        rc = session.quit()
        check(rc == 0, "merge inspector exits cleanly")
    finally:
        session.close()

    # Full message toggle with a body-bearing commit.
    msg_repo = os.path.join(root, "inspector-msg-repo")
    os.makedirs(msg_repo)
    git(msg_repo, "init", "-q", "-b", "main", ".")
    with open(os.path.join(msg_repo, "f.txt"), "w") as h:
        h.write("x\n")
    git(msg_repo, "add", ".")
    git(msg_repo, "commit", "-q", "-m", "subject here",
        "-m", "body marker line")
    session = PtySession(["show", "HEAD"], msg_repo, cols=100, lines=24)
    try:
        check(session.read_until("subject here"), "inspector shows subject")
        session.drain(0.4)
        plain = without_styles(session.output)
        check(b"m message" in plain and
              b"y copy hash" in plain and
              b"Esc back" in plain,
              "inspector footer hints mention m/y/Esc")
        session.output = b""
        session.send("m")
        check(session.read_until("body marker line"),
              "m shows the full commit message")
        session.drain(0.2)
        plain = without_styles(session.output)
        check(b"m diff" in plain and
              b"j/k scroll message" in plain and
              b"Esc back" in plain,
              "message-mode footer hints mention m/scroll/Esc")
        session.output = b""
        session.send("m")
        check(session.read_until("Files ("),
              "m again returns to the diff")
        session.output = b""
        session.send("?")
        session.drain(0.5)
        hidx = session.output.find(b"Header")
        active = set()
        if hidx >= 0:
            for seq in re.finditer(rb"\x1b\[([0-9;]*)m",
                                   session.output[:hidx]):
                codes = seq.group(1).decode("ascii").split(";")
                if codes == [""] or codes[0] == "0":
                    active = set(codes[1:])
                else:
                    active.update(codes)
        check("1" in active, "help section headings are bold")
        session.quit()
    finally:
        session.close()

    # m in the log opens the inspector directly in message mode.
    session = PtySession(["log"], msg_repo, cols=100, lines=24)
    try:
        check(session.read_until("subject here"), "log loads for m test")
        session.drain(0.4)
        session.output = b""
        session.send("m")
        check(session.read_until("body marker line"),
              "m in log opens the full commit message")
        session.quit()
    finally:
        session.close()


def test_continuous_nav(root):
    repo = make_diff_repo(os.path.join(root, "continuous-repo"))
    session = PtySession(["diff"], repo, cols=100, lines=24)
    try:
        check(session.read_until("Files (8)"), "continuous session loads")
        session.drain(0.6)
        session.send("\t")  # focus the diff pane (bin.dat patch is short)
        session.drain(0.4)
        session.send("j")  # at the bottom already: cross to code.ts
        check(session.read_until("v0 ="),
              "scrolling past the end moves to the next file")
        session.output = b""
        session.send("\x1b[F")  # End: last file, bottom
        check(session.read_until("brand new file", plain=True, timeout=10) and
              b"brand new file" in without_styles(session.output),
              "End goes to the bottom of the last file")
        session.output = b""
        session.send("\x1b[H")  # Home: first file, top
        check(session.read_until("Binary files"),
              "Home goes to the top of the first file")
        session.output = b""
        session.send("k")  # at the top of the first file: stays
        session.drain(0.5)
        check(session.proc.poll() is None,
              "scrolling up at the very top stays put")
        rc = session.quit()
        check(rc == 0, "continuous navigation session exits cleanly")
    finally:
        session.close()


def test_log_theme(repo):
    session = PtySession(["log"], repo, env_extra={"COLORFGBG": "15;0"})
    try:
        check(session.read_until("other branch secret"),
              "log loads without waiting for a background reply")
        check(b"\x1b]11;?" in session.output,
              "log queries the actual background even with COLORFGBG")
        session.drain(0.1)
        session.output = b""
        session.send(b"\x1b]11;rgb:ffff/fafa/")
        time.sleep(0.01)
        session.send(b"f0f0\x1b\\")
        check(session.read_until("other branch secret"),
              "split light background reply repaints the log")
        session.drain(0.1)
        check(b"]4;24;rgb:d6/dd/f5" in session.output.lower() and
              b"38;5;26mAlex Tester" in session.output and
              re.search(rb"38;5;27m[0-9a-f]{7}", session.output),
              "light selection, dark metadata and muted hashes override stale COLORFGBG")
        session.output = b""
        session.send("r")
        check(session.read_until(b"\x1b]11;?"), "refresh rechecks the background")
        session.send(b"\x1b]11;rgb:12/14/20\x07")
        check(session.read_until(b"]4;24;rgb:2B/33/4D"),
              "a dark background reply restores the dark palette")
        check(session.quit() == 0, "theme session exits cleanly")
    finally:
        session.close()


def test_responsive_matrix(root):
    repo = make_diff_repo(os.path.join(root, "responsive-repo"))
    for cols, lines in [(40, 10), (80, 24), (120, 30), (160, 40), (200, 50)]:
        session = PtySession(["diff", "--", "code.ts"], repo,
                             cols=cols, lines=lines)
        try:
            check(session.read_until("changed", timeout=10),
                  "diff renders at %dx%d" % (cols, lines))
            rc = session.quit()
            check(rc == 0, "diff exits cleanly at %dx%d" % (cols, lines))
        finally:
            session.close()

    # Theme selection via COLORFGBG: light palette vs dark palette, as
    # emitted in the init_color (OSC 4) sequences at startup.
    for fgbg, expected, label in [
        ("0;15", b"]4;16;rgb:dc/f0/e1", "light theme palette"),
        ("15;0", b"]4;16;rgb:20/38/2d", "dark theme palette"),
    ]:
        session = PtySession(["diff", "--", "code.ts"], repo,
                             env_extra={"COLORFGBG": fgbg})
        try:
            check(session.read_until("changed", timeout=10),
                  "diff loads with COLORFGBG=%s" % fgbg)
            session.drain(0.4)
            check(expected in session.output.lower(),
                  "theme detection selects the %s" % label)
            session.quit()
        finally:
            session.close()


def test_terminal_restoration(root):
    repo = make_repo(os.path.join(root, "restore-repo"))
    session = PtySession(["log"], repo)
    try:
        check(session.read_until("other branch secret"), "restore session loads")
        os.kill(session.proc.pid, signal.SIGTERM)
        rc = session.wait_exit(timeout=6)
        check(rc == 0, "SIGTERM exits cleanly")
        check(b"1049l" in session.output,
              "SIGTERM restores the alternate screen")
    finally:
        session.close()

    session = PtySession(["log"], repo)
    try:
        check(session.read_until("other branch secret"), "EOF session loads")
        session.close()  # closing the pty master gives the app stdin EOF
        rc = session.wait_exit(timeout=6)
        check(rc == 0, "stdin EOF exits cleanly")
    finally:
        session.close()


def test_scrollbars(root):
    thumb = "┃".encode("utf-8")
    track = "│".encode("utf-8")

    def sb_press(session, x, y):
        session.send("\x1b[<0;%d;%dM" % (x, y))
        session.send("\x1b[<0;%d;%dm" % (x, y))

    def sb_drag(session, x, y_from, y_to):
        session.send("\x1b[<0;%d;%dM" % (x, y_from))
        session.send("\x1b[<32;%d;%dM" % (x, y_to))
        session.send("\x1b[<0;%d;%dm" % (x, y_to))

    def make_large_repo(path):
        os.makedirs(path)
        git(path, "init", "-q", "-b", "main", ".")
        with open(os.path.join(path, "many.txt"), "w") as h:
            h.write("\n".join("line %03d" % i for i in range(120)) + "\n")
        git(path, "add", ".")
        git(path, "commit", "-q", "-m", "many lines base")
        t0 = 1700000000
        for i in range(1, 29):
            commit(path, "scroll commit %02d" % i, t0 + i)
        with open(os.path.join(path, "many.txt"), "w") as h:
            h.write("\n".join("head %03d" % i for i in range(120)) + "\n")
        git(path, "add", "many.txt")
        body_lines = ["body %03d" % i for i in range(1, 40)]
        body_lines.append("finalbodyline")
        message = "long message commit\n\n" + "\n".join(body_lines)
        commit(path, message, t0 + 100)
        with open(os.path.join(path, "many.txt"), "w") as h:
            h.write("\n".join("changed %03d" % i for i in range(120)) + "\n")
        for i in range(29):
            with open(os.path.join(path, "untracked%02d.txt" % i), "w") as h:
                h.write("new\n")
        with open(os.path.join(path, "zzfinal.txt"), "w") as h:
            h.write("new\n")
        return path

    def make_tiny_repo(path):
        os.makedirs(path)
        git(path, "init", "-q", "-b", "main", ".")
        t0 = 1700000000
        commit(path, "tiny one", t0)
        commit(path, "tiny two", t0 + 1)
        with open(os.path.join(path, "small.txt"), "w") as h:
            h.write("before\n")
        git(path, "add", "small.txt")
        git(path, "commit", "-q", "-m", "add small")
        with open(os.path.join(path, "small.txt"), "w") as h:
            h.write("after\n")
        return path

    tiny = make_tiny_repo(os.path.join(root, "scrollbar-tiny-repo"))
    session = PtySession(["log"], tiny, cols=80, lines=24)
    try:
        check(session.read_until("tiny two"), "tiny log loads")
        session.drain(0.5)
        check(thumb not in session.output and track not in session.output,
              "no log scrollbar when content fits the viewport")
        rc = session.quit()
        check(rc == 0, "tiny log scrollbar session exits cleanly")
    finally:
        session.close()

    session = PtySession(["diff"], tiny, cols=80, lines=24)
    try:
        check(session.read_until("after"), "tiny diff loads")
        session.drain(0.5)
        check(thumb not in session.output,
              "no diff scrollbar when the patch fits the viewport")
        rc = session.quit()
        check(rc == 0, "tiny diff scrollbar session exits cleanly")
    finally:
        session.close()

    repo = make_large_repo(os.path.join(root, "scrollbar-large-repo"))

    session = PtySession(["log"], repo, cols=22, lines=5)
    try:
        session.read_until(track)
        session.drain(0.2)
        check(session.output.count(thumb) == 1 and session.output.count(track) == 3,
              "short viewport keeps a one-cell thumb")
        # Strip color changes around the right-aligned hash and the track.
        plain = re.sub(rb"\x1b(?:\(B|\[[0-9;]*m)", b"", session.output)
        short_hash = git(repo, "rev-parse", "--short", "HEAD").stdout.strip()
        check(short_hash + b" " + track in plain,
              "narrow log leaves a column between the hash and scrollbar")
        session.quit()
    finally:
        session.close()

    session = PtySession(["log"], repo, cols=40, lines=24)
    try:
        check(session.read_until("scroll commit 28"), "scroll log loads")
        session.drain(0.5)
        check(thumb in session.output and track in session.output,
              "log scrollbar distinguishes the thumb from the track")
        session.output = b""
        sb_press(session, 40, 23)  # track below the thumb: page down
        # The first full commit after a 22-row page starts at row 3.
        check(session.read_until("scroll commit 18"),
              "log scrollbar track click pages down")
        rc = session.quit()
        check(rc == 0, "log scrollbar session exits cleanly")
    finally:
        session.close()

    session = PtySession(["log"], repo, cols=40, lines=24)
    try:
        check(session.read_until("scroll commit 28"), "drag log loads")
        session.drain(0.4)
        session.output = b""
        sb_drag(session, 40, 2, 23)
        check(session.read_until("many lines base"),
              "log scrollbar drag reaches the bottom")
        rc = session.quit()
        check(rc == 0, "log scrollbar drag session exits cleanly")
    finally:
        session.close()

    session = PtySession(["status"], repo, cols=80, lines=12)
    try:
        check(session.read_until("Untracked files (30)"),
              "scroll status loads")
        session.drain(0.5)
        check(thumb in session.output,
              "status scrollbar appears when rows exceed the viewport")
        session.output = b""
        sb_drag(session, 80, 2, 11)
        check(session.read_until("zzfinal.txt"),
              "status scrollbar drag reaches the last entry")
        rc = session.quit()
        check(rc == 0, "status scrollbar session exits cleanly")
    finally:
        session.close()

    session = PtySession(["diff"], repo, cols=80, lines=12)
    try:
        check(session.read_until("Files (31)"), "scroll diff loads")
        check(session.read_until("head 000"), "large patch loads")
        session.drain(0.6)
        check(thumb in session.output,
              "diff patch scrollbar appears for a long patch")
        session.output = b""
        sb_drag(session, 80, 2, 11)
        check(session.read_until("changed 119"),
              "diff patch scrollbar drag reaches the last line")
        rc = session.quit()
        check(rc == 0, "diff scrollbar session exits cleanly")
    finally:
        session.close()

    diff_repo = make_diff_repo(os.path.join(root, "scrollbar-filelist-repo"))
    session = PtySession(["diff"], diff_repo, cols=100, lines=8)
    try:
        check(session.read_until("Files (8)"), "file-list scrollbar loads")
        session.drain(0.5)
        check(thumb in session.output,
              "file-list scrollbar appears when files exceed the viewport")
        session.output = b""
        sb_press(session, 24, 7)  # file-list track below the thumb
        # Toggle the tree twice so the full rows repaint: ncurses diffs only
        # changed cells, and the indented row shares its ".txt" cells.
        session.send("tt")
        check(session.read_until("nested.txt"),
              "file-list scrollbar track click pages the list")
        rc = session.quit()
        check(rc == 0, "file-list scrollbar session exits cleanly")
    finally:
        session.close()

    session = PtySession(["log"], tiny, cols=80, lines=10)
    try:
        check(session.read_until("tiny two"), "help scrollbar log loads")
        session.send("?")
        check(session.read_until("PrettyGit %s - log view" % VERSION),
              "help opens for scrollbar test")
        session.drain(0.4)
        check(thumb in session.output,
              "help scrollbar appears when help exceeds the viewport")
        session.output = b""
        # Modal at 80x10: box cols 3..78 (1-based), scrollbar column 77,
        # content rows 3..8 (1-based).
        sb_drag(session, 77, 3, 8)
        check(session.read_until("never writes repository files"),
              "help scrollbar drag reaches the last line")
        rc = session.quit()
        check(rc == 0, "help scrollbar session exits cleanly")
    finally:
        session.close()

    session = PtySession(["show", "HEAD"], repo, cols=80, lines=12)
    try:
        check(session.read_until("long message commit"),
              "inspector message scrollbar loads")
        session.send("m")
        check(session.read_until("body 001"), "inspector message shown")
        session.drain(0.4)
        check(thumb in session.output,
              "inspector message scrollbar appears for a long message")
        session.output = b""
        sb_drag(session, 80, 4, 11)
        check(session.read_until("finalbodyline"),
              "inspector message scrollbar drag reaches the last line")
        rc = session.quit()
        check(rc == 0, "inspector message scrollbar session exits cleanly")
    finally:
        session.close()


def test_diff_affordances(root):
    repo = make_diff_repo(os.path.join(root, "affordance-repo"))

    session = PtySession(["diff"], repo, cols=160, lines=24)
    try:
        check(session.read_until("Files (8)"), "affordance diff loads")
        session.drain(0.3)
        session.output = b""
        session.send("j")  # bin.dat -> code.ts
        check(session.read_until("changed"), "affordance patch loads")
        session.drain(0.5)
        check("│".encode("utf-8") in session.output,
              "side-by-side center separator is drawn")
        session.output = b""
        session.send("s")  # unified: separator must disappear
        session.drain(0.5)
        check("│".encode("utf-8") not in session.output,
              "unified layout has no center separator")
        rc = session.quit()
        check(rc == 0, "affordance SBS session exits cleanly")
    finally:
        session.close()

    session = PtySession(["diff"], repo, cols=80, lines=24)
    try:
        check(session.read_until("Files (8)"), "hscroll diff loads")
        session.send("jjj")  # -> longline.txt
        session.drain(0.8)
        check("─".encode("utf-8") not in session.output,
              "no horizontal scrollbar is drawn for a long line")
        session.output = b""
        for _ in range(40):
            session.send("\x1b[C")  # Right arrow
        check(session.read_until("ENDMARKER"),
              "Right arrows scroll the long line to its end")
        session.output = b""
        session.send("m")  # no commit message in a working-tree diff
        check(session.read_until("open the inspector"),
              "m in diff explains where commit messages live")
        rc = session.quit()
        check(rc == 0, "hscroll session exits cleanly")
    finally:
        session.close()

    narrow = os.path.join(root, "narrow-basename-repo")
    os.makedirs(narrow)
    git(narrow, "init", "-q", "-b", "main", ".")
    with open(os.path.join(narrow, "averyverylongname.txt"), "w") as h:
        h.write("one\n")
    with open(os.path.join(narrow, "big.txt"), "w") as h:
        h.write("base\n")
    git(narrow, "add", ".")
    git(narrow, "commit", "-q", "-m", "base")
    with open(os.path.join(narrow, "averyverylongname.txt"), "w") as h:
        h.write("two\n")
    with open(os.path.join(narrow, "big.txt"), "a") as h:
        for i in range(150):
            h.write("added %d\n" % i)
    session = PtySession(["diff"], narrow, cols=80, lines=24)
    try:
        check(session.read_until("Files (2)"), "narrow file list loads")
        session.drain(0.5)
        check(b"averyverylongname.txt" in session.output,
              "long basename is not hidden by counts at narrow width")
        rc = session.quit()
        check(rc == 0, "narrow file list session exits cleanly")
    finally:
        session.close()


def test_inline_changes(root):
    path = os.path.join(root, "inline")
    os.makedirs(path)
    git(path, "init", "-q")
    filename = os.path.join(path, "demo.ts")
    with open(filename, "w") as handle:
        handle.write('const x = "before OLD after";\n')
    git(path, "add", "demo.ts")
    with open(filename, "w") as handle:
        handle.write('const x = "before NEW after";\n')
    for cols, args, colors in [(100, [], "15;0"), (160, ["--no-highlight"], "0;15")]:
        session = PtySession(["diff"] + args, path, cols=cols,
                             env_extra={"COLORFGBG": colors})
        try:
            check(session.read_until("NEW"), "paired lines render at %d columns" % cols)
            session.drain(0.1)
            check(b"48;5;33mOLD" in session.output and
                  b"48;5;32mNEW" in session.output and
                  b"48;5;16m after" in session.output,
                  "only the replacement gets stronger tints at %d columns" % cols)
            session.quit()
        finally:
            session.close()


def test_diff_gutters(root):
    path = os.path.join(root, "diff-gutters")
    os.makedirs(path)
    git(path, "init", "-q")
    with open(os.path.join(path, "demo.txt"), "w") as handle:
        handle.write("first\nold\n\nlast\n")
    git(path, "add", "demo.txt")
    with open(os.path.join(path, "demo.txt"), "w") as handle:
        handle.write("first\nnew\n" + "extra\n" * 9 + "\nlast\n")

    # The old side has one-digit numbers, the new side has two digits.
    session = PtySession(["diff"], path, cols=160, env_extra={"TERM": "xterm"})
    try:
        check(session.read_until("last"), "unequal diff columns load")
        plain = re.sub(rb"\x1b(?:\(B|\[[0-9;]*m)", b"", session.output)
        check(b" 2 - old" in plain and b" 2 + new" in plain,
              "both gutters reserve two digits and separate signs from text")
        check(plain.count("·".encode()) == 9,
              "basic colors mark missing rows and leave real blank lines clear")
        session.quit()
    finally:
        session.close()


def test_focus_selection(root):
    def sgr_before(output, needle):
        idx = output.rfind(needle)
        if idx < 0:
            return []
        prefix = output[max(0, idx - 200):idx]
        codes = []
        for seq in re.findall(rb"\x1b\[([0-9;]*)m", prefix)[-2:]:
            codes += seq.decode("ascii", "replace").split(";")
        return codes

    repo = make_status_repo(os.path.join(root, "focus-status-repo"))
    session = PtySession(["status"], repo, cols=80, lines=24)
    try:
        check(session.read_until("conflict.txt"), "focus status loads")
        session.drain(0.4)
        session.output = b""
        session.send("j")  # select the conflicted entry (code U, red)
        session.drain(0.5)
        codes = sgr_before(session.output, b"U")
        check("4" in codes and "31" in codes,
              "selected status letter keeps its semantic colour (U red/underlined)")
        rc = session.quit()
        check(rc == 0, "focus status session exits cleanly")
    finally:
        session.close()

    repo = make_diff_repo(os.path.join(root, "focus-diff-repo"))
    session = PtySession(["diff"], repo, cols=100, lines=24)
    try:
        check(session.read_until("Files (8)"), "focus diff loads")
        session.drain(0.4)
        session.send("\t")  # focus the diff pane
        session.drain(0.4)
        session.output = b""
        session.send("G")  # cross-file jump: selects untracked.txt
        session.drain(0.6)
        codes = sgr_before(session.output, b"untracked.txt")
        check("▎".encode() in session.output and "4" not in codes and
              b"48;5;28m" in session.output,
              "unfocused selection keeps the marker and a subdued background")
        rc = session.quit()
        check(rc == 0, "focus diff session exits cleanly")
    finally:
        session.close()


def test_diff_dir_collapse(root):
    repo = make_diff_repo(os.path.join(root, "dir-collapse-repo"))
    with open(os.path.join(repo, "sub", "extra.txt"), "w") as h:
        h.write("first\nsecond\n")
    git(repo, "add", "-N", "sub/extra.txt")
    session = PtySession(["diff"], repo, cols=100, lines=24)
    try:
        check(session.read_until("Files (9)"), "dir-collapse diff loads")
        check(session.read_until("sub (2)"),
              "directory header is shown in the file list")
        check(session.read_until("nested.txt"),
              "nested entry is visible before collapsing")
        session.drain(0.4)
        session.output = b""
        # Rows (0-based): 0 branch, 1 Files, 2 root header, 3..8 root
        # entries, 9 sub header, 10..11 sub files, 12 untracked.txt.
        # Click the sub header (SGR y=10).
        session.send("\x1b[<0;5;10M")
        session.send("\x1b[<0;5;10m")
        session.drain(0.6)
        check("nested.txt" not in session.output.decode("utf-8", "replace"),
              "clicking a directory header collapses its group")
        check("▸" in session.output.decode("utf-8", "replace"),
              "collapsed directory shows the collapsed marker")
        check(re.search(rb"\+3\s+-1", session.output),
              "collapsed group sums both files and excludes root changes")
        session.output = b""
        session.send("/nested\r")  # search must expand + select the match
        check(session.read_until("nested.txt", plain=True),
              "search expands the matching file's directory")
        session.drain(0.4)
        session.output = b""
        session.send("kk")  # past extra.txt to the sub directory header
        session.drain(0.4)
        session.output = b""
        session.send("\r")  # collapse it from the keyboard
        session.drain(0.5)
        check(b"nested.txt" not in without_styles(session.output),
              "Enter on a directory header collapses it")
        session.output = b""
        session.send("\r")  # cursor stayed on the header: reopen it
        check(session.read_until("nested.txt", plain=True),
              "Enter on the collapsed header reopens it")
        rc = session.quit()
        check(rc == 0, "dir-collapse session exits cleanly")
    finally:
        session.close()


def test_diff_file_tree(root):
    repo = os.path.join(root, "file-tree-repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    feature = os.path.join(
        "apps", "lending", "src", "service", "screens",
        "beneficial-owners-identification-experience")
    files = [
        ("root.txt", "root line\n"),
        (os.path.join(feature, "api", "one.ts"),
         "const one = 1;\nconst oneB = 2;\n"),
        (os.path.join(feature, "api", "two.ts"),
         "const two = 2;\nconst twoB = 3;\nconst twoC = 4;\n"),
        (os.path.join(feature, "hooks", "use.ts"),
         "export const hook = 4;\n"),
        (os.path.join(feature, "queries", "get.ts"),
         "query one\nquery two\nquery three\nquery four\nquery five\n"),
    ]
    for rel, content in files:
        path = os.path.join(repo, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write(content)
    git(repo, "add", "-N", ".")

    session = PtySession(["diff"], repo, cols=100, lines=24)
    try:
        check(session.read_until("Files (5)"), "file-tree diff loads")
        check(session.read_until("Root (5)"),
              "root header totals the whole changed tree")
        check(session.read_until("api (2)") and
              session.read_until("hooks (1)") and
              session.read_until("queries (1)"),
              "compressed deep node keeps child labels distinguishable")
        check(session.read_until("two.ts"),
              "deep file is visible before collapsing")
        check(b"+12" in session.output,
              "file-tree title keeps total added counts")
        session.drain(0.4)

        # Collapse Root (SGR row 3), then search into its hidden subtree.
        session.output = b""
        session.send("\x1b[<0;5;3M")
        session.send("\x1b[<0;5;3m")
        session.drain(0.5)
        text = session.output.decode("utf-8", "replace")
        check("one.ts" not in text and "two.ts" not in text and
              "use.ts" not in text and "get.ts" not in text,
              "collapsing Root hides the whole changed tree")
        check("▸" in text, "collapsed Root shows the collapsed marker")
        session.output = b""
        session.send("/two.ts\r")
        check(session.read_until("const two = 2;", plain=True),
              "search expands a collapsed Root and opens the file")
        session.drain(0.4)
        plain = without_styles(session.output)
        check(b"api (2)" in plain and b"two.ts" in plain,
              "search into a collapsed Root redraws the file row and parent header")
        session.send("\x1b")  # clear search before the next collapsed-node search
        session.drain(0.3)

        session.output = b""
        # SGR rows (1-based): 1 branch, 2 Files, 3 Root, 4 compressed node.
        session.send("\x1b[<0;5;4M")
        session.send("\x1b[<0;5;4m")
        session.drain(0.6)
        text = session.output.decode("utf-8", "replace")
        check("two.ts" not in text and "one.ts" not in text and
              "use.ts" not in text and "get.ts" not in text,
              "clicking the shared compressed node hides its subtree")
        check("▸" in text,
              "collapsed compressed node shows the collapsed marker")
        session.output = b""
        session.send("/two.ts\r")
        check(session.read_until("const two = 2;", plain=True),
              "search expands hidden ancestors and opens the file")
        session.drain(0.4)
        plain = without_styles(session.output)
        check(b"api (2)" in plain and b"two.ts" in plain,
              "search expands the redrawn file row and parent header")
        rc = session.quit()
        check(rc == 0, "file-tree session exits cleanly")
    finally:
        session.close()


def test_diff_tree_refresh_preserve(root):
    repo = os.path.join(root, "tree-refresh-repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    files = [
        ("apps/shared/feature/alpha/one.ts", "const one = 1;\n"),
        ("apps/shared/feature/alpha/two.ts", "const two = 2;\n"),
        ("apps/shared/feature/beta/three.ts", "const three = 3;\n"),
    ]
    for rel, content in files:
        path = os.path.join(repo, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write(content)
    git(repo, "add", "-N", ".")

    session = PtySession(["diff"], repo, cols=100, lines=24)
    try:
        check(session.read_until("Files (3)"), "tree-refresh diff loads")
        check(session.read_until("alpha (2)") and
              session.read_until("beta (1)"),
              "shared top node shows its child directories")
        session.drain(0.4)
        session.output = b""
        # SGR row 3: branch, Files, depth-0 shared compressed node.
        session.send("\x1b[<0;5;3M")
        session.send("\x1b[<0;5;3m")
        session.drain(0.5)
        text = session.output.decode("utf-8", "replace")
        check("one.ts" not in text and "two.ts" not in text and
              "three.ts" not in text,
              "clicking the shared top node hides every file")
        check("▸" in text, "collapsed shared top node shows collapsed marker")
        session.output = b""
        session.send("r")
        check(session.read_until("Refreshed"),
              "refresh completes after collapsing the selected file's node")
        session.drain(0.4)
        plain = without_styles(session.output)
        check(b"alpha (2)" not in plain and b"beta (1)" not in plain and
              b"A one.ts" not in plain and b"A two.ts" not in plain and
              b"A three.ts" not in plain,
              "refresh keeps the collapsed node hidden")
        session.output = b""
        session.send("\r")
        check(session.read_until("alpha (2)", plain=True) and
              session.read_until("one.ts", plain=True),
              "Enter on the refreshed collapsed header reopens the subtree")
        rc = session.quit()
        check(rc == 0, "tree-refresh session exits cleanly")
    finally:
        session.close()


def test_diff_tree_refresh_viewport(root):
    repo = os.path.join(root, "tree-refresh-viewport-repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    for i in range(12):
        rel = os.path.join("dir", "part%02d" % (i % 3), "file%02d.txt" % i)
        path = os.path.join(repo, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write("line %02d\n" % i)
    git(repo, "add", "-N", ".")

    session = PtySession(["diff"], repo, cols=100, lines=8)

    def repaint_scrolled_list():
        # Toggling the sidebar off and on makes ncurses repaint every file
        # row instead of only changed cells. Ignore the hidden-sidebar frame:
        # its header deliberately shows the selected file path, not the
        # scrolled viewport redrawn when the sidebar returns.
        session.output = b""
        session.send("t")
        session.read_until("1/12", plain=True)
        session.drain(0.2)
        session.output = b""
        session.send("t")
        session.drain(0.6)
        return without_styles(session.output)

    try:
        check(session.read_until("Files (12)"), "refresh-viewport diff loads")
        check(session.read_until("line 00", plain=True),
              "refresh-viewport initial patch loads")
        session.drain(0.5)
        session.output = b""
        for _ in range(6):
            session.send("\x1b[<65;10;5M")  # wheel down over the file pane
        session.drain(0.6)
        plain = repaint_scrolled_list()
        check(b"file00.txt" not in plain and b"file11.txt" in plain,
              "wheel scrolling moves the selected first row offscreen")
        session.output = b""
        session.send("r")
        check(session.read_until("Refreshed"),
              "refresh completes with the selection scrolled away")
        session.drain(0.4)
        check(session.read_until("line 00", plain=True),
              "refreshed patch reloads without scrolling the list")
        plain = repaint_scrolled_list()
        check(b"file00.txt" not in plain and b"file11.txt" in plain,
              "refresh keeps the scrolled viewport instead of snapping to selection")
        rc = session.quit()
        check(rc == 0, "refresh-viewport session exits cleanly")
    finally:
        session.close()


def test_diff_tree_orderfile(root):
    repo = os.path.join(root, "tree-order-repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    git(repo, "commit", "-q", "--allow-empty", "-m", "base")
    files = [
        ("a/b/one.ts", "const one = 1;\n"),
        ("a/z.txt", "const z = 3;\n"),
        ("a/b/two.ts", "const two = 2;\n"),
        ("root.txt", "const root = 4;\n"),
    ]
    for rel, content in files:
        path = os.path.join(repo, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write(content)
    order = os.path.join(repo, ".order")
    with open(order, "w") as handle:
        handle.write("a/b/one.ts\na/z.txt\na/b/two.ts\nroot.txt\n")
    git(repo, "config", "diff.orderFile", order)
    git(repo, "add", "a/b/one.ts", "a/z.txt", "a/b/two.ts", "root.txt")

    session = PtySession(["diff", "--staged"], repo, cols=100, lines=24)
    try:
        check(session.read_until("Files (4)"), "orderFile diff loads")
        session.drain(0.5)
        text = without_styles(session.output)
        names = [b"one.ts", b"two.ts", b"z.txt", b"root.txt"]
        positions = [text.find(name) for name in names]
        check(all(pos >= 0 for pos in positions) and
              positions == sorted(positions),
              "orderFile metadata is sorted before building the tree")
        rc = session.quit()
        check(rc == 0, "orderFile session exits cleanly")
    finally:
        session.close()


def test_diff_tree_narrow_labels(root):
    repo = os.path.join(root, "tree-narrow-repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    base = os.path.join("apps", "lending", "screens")
    sibling_a = os.path.join(
        base, "beneficial-owners-identification-experience-alpha")
    sibling_b = os.path.join(
        base, "beneficial-owners-identification-experience-beta")
    files = [
        (os.path.join(sibling_a, "one.ts"), "const one = 1;\n"),
        (os.path.join(sibling_b, "two.ts"), "const two = 2;\n"),
    ]
    for rel, content in files:
        path = os.path.join(repo, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write(content)
    git(repo, "add", "-N", ".")

    session = PtySession(["diff"], repo, cols=80, lines=24)
    try:
        check(session.read_until("Files (2)"), "narrow-label diff loads")
        session.drain(0.4)
        session.output = b""
        # Shrink sidebar to its 16-column minimum, then repaint the full
        # rows (ncurses otherwise keeps unchanged tail cells).
        session.send("---tt")
        session.drain(0.8)
        plain = without_styles(session.output)
        valid = True
        try:
            plain.decode("utf-8")
        except UnicodeDecodeError:
            valid = False
        check(valid and b"\xef\xbf\xbd" not in plain,
              "narrow header labels stay valid UTF-8")
        check(b"alpha" in plain and b"beta" in plain,
              "narrow labels keep distinguishing tails of long siblings")
        check(plain.count(b"(1)") >= 2,
              "narrow labels keep group count suffixes visible")
        rc = session.quit()
        check(rc == 0, "narrow-label session exits cleanly")
    finally:
        session.close()


def test_search_highlights(root):
    repo = make_diff_repo(os.path.join(root, "highlight-search"))

    def marked(output, word, current):
        # ncurses may emit foreground and background separately.
        attrs = rb"(?:0;)?(?:1;4|4;1)" if current else rb"(?:0;)?4"
        return re.search(rb"\x1b\[" + attrs + rb"m(?:\x1b\[[0-9;]*m)*" +
                         re.escape(word), output) is not None

    for args, ready, query, word in [
            (["log"], "feature change", "CHANGE", b"change"),
            (["status"], "oldname.txt", "txt", b"txt"),
            (["diff"], "Binary files", "code.ts", b"code.ts")]:
        session = PtySession(args, repo, cols=120)
        try:
            check(session.read_until(ready), args[0] + " ready for highlighting")
            session.output = b""
            session.send("/" + query + "\r")
            check(session.read_until("match(es)") and marked(session.output, word, True),
                  args[0] + " emphasizes the current match")
            if args[0] == "status":
                check(marked(session.output, word, False), "other paths are underlined")
            if args[0] == "diff":
                check(session.read_until("changed"), "matched file loads")
                # Cover the list first so ncurses repaints unchanged cells.
                session.send("?")
                session.read_until(" - diff view")
                session.resize(128, 26)
                session.output = b""
                session.send("?")
                check(session.read_until("Files (8)") and session.read_until(word)
                      and marked(session.output, word, True),
                      "file match remains current after patch load and resize")
            session.quit()
        finally:
            session.close()

    with open(os.path.join(repo, "mod.txt"), "a") as handle:
        handle.write("HiT + hit\n")
    session = PtySession(["diff", "--no-highlight", "--", "mod.txt"], repo, cols=110)
    try:
        check(session.read_until("HiT + hit"), "plain patch loads repeated text")
        session.output = b""
        session.send("/hit\r")
        check(session.read_until("1 match") and marked(session.output, b"HiT", True)
              and marked(session.output, b"hit", True),
              "both occurrences on the current line stand out without syntax colors")
        session.quit()
    finally:
        session.close()

    for cols, term, background in [(110, "xterm-256color", "15;0"),
                                    (160, "xterm-256color", "0;15"),
                                    (110, "xterm", "15;0")]:
        label = "%s %s %d" % (term, background, cols)
        session = PtySession(["diff", "--", "code.ts"], repo, cols=cols,
                             env_extra={"TERM": term, "COLORFGBG": background})
        try:
            check(session.read_until("changed"), label + " loads syntax fixture")
            session.output = b""
            session.send("/const\r")
            check(session.read_until("match(es)") and
                  marked(session.output, b"const", True) and
                  marked(session.output, b"const", False),
                  label + " distinguishes current and other keywords")
            if term == "xterm-256color":
                for bg in (16, 17):
                    check(re.search(rb"38;5;19m\x1b\[48;5;%dmconst" % bg, session.output),
                          label + " keeps keyword foreground and tint %d" % bg)
            session.output = b""
            session.send("n")
            session.drain(0.3)
            check(marked(session.output, b"const", True) and
                  marked(session.output, b"const", False),
                  label + " moves emphasis to the next line")
            session.send("\x1b")
            check(session.read_until("cleared"), label + " clears highlights")
            session.quit()
        finally:
            session.close()


def test_search(repo):
    session = PtySession([], repo)
    try:
        check(session.read_until("merge feature branch"), "search view loads")
        session.send("/feature only\r")
        found = session.read_until("1 match", timeout=5)
        check(found, "search reports matches in loaded commits")
        session.send("n")
        session.drain()
        session.send("N")
        session.drain()
        session.send("\x1b")  # clear the confirmed search
        # ncurses may diff the footer, writing only the changed suffix.
        check(session.read_until("cleared"),
              "Esc clears an active search")
        # Contains 'q': proves search editing captures letters instead of
        # quitting, and reports no matches.
        session.send("/no-quick-match\r")
        check(session.read_until("No matches"), "search reports no matches")
        session.quit()
    finally:
        session.close()


def test_refresh_and_readonly(repo):
    before = repo_snapshot(repo)
    session = PtySession([], repo)
    try:
        check(session.read_until("merge feature branch"), "refresh view loads")
        session.send("g")
        session.drain()
        session.send("g")
        session.drain()
        session.send("r")
        check(session.read_until("Refreshed"), "r refreshes local history")
        rc = session.quit()
        check(rc == 0, "session exits cleanly")
    finally:
        session.close()
    after = repo_snapshot(repo)
    check(before == after, "repository state is unchanged (read-only)")

    # A commit made externally appears after refresh.
    session = PtySession([], repo)
    try:
        check(session.read_until("merge feature branch"),
              "external-change session loads")
        t = int(time.time())
        commit(repo, "after refresh marker", t)
        session.send("r")
        check(session.read_until("after refresh marker"),
              "refresh picks up new local commits")
        # Baseline after the intentional external commit made above.
        before = repo_snapshot(repo)
        rc = session.quit()
        check(rc == 0, "refresh session exits cleanly")
        check(repo_snapshot(repo) == before,
              "refresh session is read-only after the external commit")
    finally:
        session.close()


def test_resize_and_small(repo):
    session = PtySession([], repo, cols=80, lines=24)
    try:
        check(session.read_until("merge feature branch"), "resize view loads")
        session.resize(40, 10)
        session.drain(0.6)
        check(session.proc.poll() is None, "survives shrinking the terminal")
        session.resize(120, 40)
        session.drain(0.6)
        check(session.proc.poll() is None, "survives growing the terminal")
        session.send("j")
        session.drain()
        rc = session.quit()
        check(rc == 0, "exits cleanly after resizes")
    finally:
        session.close()

    session = PtySession([], repo, cols=10, lines=3)
    try:
        session.drain(0.8)
        session.send("j")
        session.drain(0.4)
        session.send("k")
        session.drain(0.4)
        check(session.proc.poll() is None,
              "very small terminal does not crash")
        rc = session.quit()
        check(rc == 0, "very small terminal exits cleanly")
    finally:
        session.close()


def make_large_repo(path, count=620):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    # git() in this module has no stdin support; use subprocess directly.
    env = base_env()
    tree = subprocess.run(
        ["git", "mktree"], cwd=path, env=env, input="",
        capture_output=True, text=True, check=True, timeout=30,
    ).stdout.strip()
    now = int(time.time())
    parent = None
    for i in range(count):
        stamp = "%d +0000" % (now - (count - i) * 3600)
        msg = "commit-%04d %s" % (i, "x" * 10000 if i == 0 else "regular")
        args = ["git", "commit-tree", tree]
        if parent:
            args += ["-p", parent]
        args += ["-m", msg]
        e = dict(env)
        e.update({"GIT_AUTHOR_DATE": stamp, "GIT_COMMITTER_DATE": stamp})
        parent = subprocess.run(
            args, cwd=path, env=e, capture_output=True, text=True,
            check=True, timeout=30,
        ).stdout.strip()
    git(path, "update-ref", "refs/heads/main", parent)
    git(path, "symbolic-ref", "HEAD", "refs/heads/main")
    return path


_LARGE_REPO_CACHE = {}


def _large_repo_intact(path, count):
    if not os.path.isdir(path):
        return False
    try:
        result = git(path, "rev-list", "--count", "HEAD", check_rc=False)
    except Exception:
        return False
    return (result.returncode == 0
            and result.stdout.decode().strip() == str(count))


def shared_large_repo(root, count, dirname):
    """Build a linear-history fixture once per run and reuse it read-only.

    Keyed by commit count, so test_paging and test_go_end share the
    620-commit history (620 commit-tree invocations saved) in either
    order, while a single test run alone still builds it lazily. A
    cached path that no longer passes the integrity check (e.g. its
    temporary root was removed) is rebuilt under the current root.
    """
    cached = _LARGE_REPO_CACHE.get(count)
    if cached and _large_repo_intact(cached, count):
        return cached
    path = os.path.join(root, dirname)
    if _large_repo_intact(path, count):
        _LARGE_REPO_CACHE[count] = path
        return path
    if os.path.isdir(path) and not os.path.islink(path):
        shutil.rmtree(path)
    elif os.path.lexists(path):
        os.unlink(path)
    make_large_repo(path, count=count)
    if not _large_repo_intact(path, count):
        raise RuntimeError(
            "large repo fixture failed integrity check: %s (%d commits)"
            % (path, count))
    _LARGE_REPO_CACHE[count] = path
    return path


def test_paging(root):
    repo = shared_large_repo(root, 620, "large-repo")
    session = PtySession(["log", "HEAD"], repo)
    try:
        check(session.read_until("commit-0619"),
              "large repo: first page of 500 loads")
        session.output = b""
        session.send("G")  # End: jump to the oldest commit via paging
        check(session.read_until("commit-0000", timeout=15),
              "End loads the last page on demand")
        session.output = b""
        session.send("\x1b[H")  # Home
        check(session.read_until("commit-0619", timeout=15),
              "Home reloads the first page")
        rc = session.quit()
        check(rc == 0, "large repo session exits cleanly")
    finally:
        session.close()


def test_go_end(root):
    """Focused go_end coverage: probe shapes, repeat jumps, -n budgets
    and a failing count after a successful probe page."""
    # Exactly one full page: the probe page comes back empty and still
    # proves the end of history.
    repo = shared_large_repo(root, 500, "goend-500")
    session = PtySession(["log"], repo)
    try:
        check(session.read_until("commit-0499"),
              "500-commit repo loads its single page")
        session.output = b""
        session.send("G")
        check(session.read_until("commit-0000", timeout=15),
              "G lands on the oldest commit via an empty probe page")
        rc = session.quit()
        check(rc == 0, "500-commit G session exits cleanly")
    finally:
        session.close()

    # One commit past the first page: the probe fetches a single commit.
    repo = shared_large_repo(root, 501, "goend-501")
    session = PtySession(["log"], repo)
    try:
        check(session.read_until("commit-0500"),
              "501-commit repo loads the first page")
        session.output = b""
        session.send("G")
        check(session.read_until("commit-0000", timeout=15),
              "G lands on the oldest commit via a one-commit probe")
        session.output = b""
        session.send("G")
        session.drain(0.4)
        session.output = b""
        session.send("k")
        check(session.read_until("commit-0001", timeout=5),
              "repeat G keeps the selection on the oldest commit")
        rc = session.quit()
        check(rc == 0, "501-commit G session exits cleanly")
    finally:
        session.close()

    # -n budgets: the jump target is capped by the explicit limit.
    repo = shared_large_repo(root, 620, "goend-620")
    for limit, marker, label in (
        ("500", "commit-0120", "-n 500 caps the jump at the 500th commit"),
        ("501", "commit-0119", "-n 501 caps the jump at the 501st commit"),
    ):
        session = PtySession(["log", "-n", limit], repo)
        try:
            check(session.read_until("commit-0619"), "%s loads" % label)
            session.output = b""
            session.send("G")
            check(session.read_until(marker, timeout=15), label)
            rc = session.quit()
            check(rc == 0, "%s session exits cleanly" % label)
        finally:
            session.close()

    session = PtySession(["log", "-n", "0"], repo)
    try:
        check(session.read_until("No commits were requested",
                                 timeout=15), "-n 0 loads the empty state")
        session.output = b""
        session.send("G")
        check(session.read_until("No commits found", timeout=15),
              "-n 0 reports no commits under G")
        rc = session.quit()
        check(rc == 0, "-n 0 session exits cleanly")
    finally:
        session.close()

    # A successful probe followed by a failing count must leave the
    # session usable: the probe page stays, navigation still responds.
    repo = shared_large_repo(root, 1700, "goend-1700")
    fake_dir = tempfile.mkdtemp(prefix="prettygit-fakegit-count-")
    try:
        fake = os.path.join(fake_dir, "git")
        real_git = subprocess.run(
            ["which", "git"], capture_output=True, text=True,
            check=True).stdout.strip()
        with open(fake, "w") as handle:
            handle.write(
                "#!/bin/sh\n"
                "if [ \"$2\" = \"rev-list\" ] && [ \"$3\" = \"--count\" ]; "
                "then\n"
                "echo 'fake count failed' >&2\n"
                "exit 42\n"
                "fi\n"
                "exec %s \"$@\"\n" % real_git)
        os.chmod(fake, 0o755)
        path = fake_dir + os.pathsep + os.environ.get("PATH", "")
        session = PtySession(["log"], repo, env_extra={"PATH": path})
        try:
            check(session.read_until("commit-1699"),
                  "1700-commit repo loads with passthrough git")
            session.output = b""
            session.send("G")
            check(session.read_until("fake count failed", timeout=20),
                  "failing count after a probe surfaces the error")
            session.output = b""
            session.send("j")
            check(session.read_until("commit-1698", timeout=5),
                  "navigation still works after the failed count")
            rc = session.quit()
            check(rc == 0, "failed-count session exits cleanly")
        finally:
            session.close()
    finally:
        shutil.rmtree(fake_dir, ignore_errors=True)


def test_mouse(repo):
    session = PtySession([], repo)
    try:
        check(session.read_until("merge feature branch"), "mouse view loads")
        # SGR wheel-down / wheel-up over the pane, then a click on line 3.
        session.send("\x1b[<65;10;5M")
        session.drain(0.5)
        check(session.proc.poll() is None, "wheel down is handled")
        session.send("\x1b[<64;10;5M")
        session.drain(0.5)
        check(session.proc.poll() is None, "wheel up is handled")
        session.send("\x1b[<0;5;3M")
        session.drain(0.5)
        check(session.proc.poll() is None, "mouse click is handled")
        session.send("\x1b[<0;5;3m")
        session.drain(0.3)
        rc = session.quit()
        check(rc == 0, "exits cleanly after mouse input")
    finally:
        session.close()


def test_empty_repo():
    path = tempfile.mkdtemp(prefix="prettygit-empty-")
    try:
        git(path, "init", "-q", "-b", "main", ".")
        for args in ([], ["log", "HEAD"]):
            session = PtySession(args, path)
            try:
                check(session.read_until("No commits"),
                      "empty/unborn repository shows an empty state (%s)" % args)
                check(session.read_until("no commits yet") or
                      session.read_until("No commits match"),
                      "empty state explains itself (%s)" % args)
                rc = session.quit()
                check(rc == 0, "empty repository exits cleanly (%s)" % args)
            finally:
                session.close()
    finally:
        shutil.rmtree(path, ignore_errors=True)


def test_fake_git_failure(repo):
    fake_dir = tempfile.mkdtemp(prefix="prettygit-fakegit-")
    try:
        fake = os.path.join(fake_dir, "git")
        with open(fake, "w") as handle:
            handle.write("#!/bin/sh\necho 'fake git exploded' >&2\nexit 42\n")
        os.chmod(fake, 0o755)
        path = fake_dir + os.pathsep + os.environ.get("PATH", "")
        session = PtySession([], repo, env_extra={"PATH": path})
        try:
            found = session.read_until("fake git exploded", timeout=5)
            rc = session.wait_exit()
            check(found, "git subprocess failure is surfaced, not hidden")
            check(rc not in (0, None),
                  "git subprocess failure exits nonzero")
        finally:
            session.close()
    finally:
        shutil.rmtree(fake_dir, ignore_errors=True)




def make_watch_log_repo(path):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    with open(os.path.join(path, "tracked.txt"), "w") as handle:
        handle.write("base\n")
    git(path, "add", "tracked.txt")
    t0 = 1700000000
    git(path, "commit", "-q", "-m", "watch base commit",
        env_extra={"GIT_AUTHOR_DATE": "%d +0000" % t0,
                   "GIT_COMMITTER_DATE": "%d +0000" % t0})
    commit(path, "watch middle commit", t0 + 3600)
    commit(path, "watch tip commit", t0 + 7200)
    return path


def make_watch_status_repo(path):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    for name, content in (
        ("a.txt", "a base\n"),
        ("z.txt", "z base\n"),
    ):
        with open(os.path.join(path, name), "w") as handle:
            handle.write(content)
    git(path, "add", ".")
    commit(path, "watch status base", 1700000000)
    with open(os.path.join(path, "a.txt"), "a") as handle:
        handle.write("a-unstaged-marker\n")
    with open(os.path.join(path, "z.txt"), "a") as handle:
        handle.write("z-unstaged-marker\n")
    return path


def make_watch_diff_repo(path):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    with open(os.path.join(path, "file.txt"), "w") as handle:
        handle.write("one\ntwo\nthree\n")
    git(path, "add", "file.txt")
    commit(path, "watch diff base", 1700000000)
    with open(os.path.join(path, "file.txt"), "a") as handle:
        handle.write("initial-unstaged-line\n")
    return path


def make_watch_hscroll_repo(path):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    old_line = "x" * 90 + "HSCROLL-OLD\n"
    new_line = "x" * 90 + "HSCROLL-NEW\n"
    with open(os.path.join(path, "file.txt"), "w") as handle:
        handle.write(old_line + "tail\n")
    git(path, "add", "file.txt")
    commit(path, "watch hscroll base", 1700000000)
    with open(os.path.join(path, "file.txt"), "w") as handle:
        handle.write(new_line + "tail\n")
    return path


def test_watch_smoke(root):
    repo = make_watch_log_repo(os.path.join(root, "watch-smoke"))
    session = PtySession(["log", "--watch"], repo)
    try:
        check(session.read_until("Live refresh enabled", timeout=6),
              "successful watch start shows the footer toast")
        check(session.read_until("watch tip commit"),
              "watch smoke view loads")
        with open(os.path.join(repo, "tracked.txt"), "a") as handle:
            for i in range(20):
                handle.write("burst line %d\n" % i)
        for i in range(5):
            with open(os.path.join(repo, "burst-%d.txt" % i), "w") as handle:
                handle.write("x\n")
        rc = session.quit()
        check(rc == 0, "immediate quit after a change burst exits cleanly")
        check(b"1049l" in session.output,
              "terminal is restored after quitting a watch burst")
    finally:
        session.close()


def test_watch_refresh(root):
    # (1) Log: external refs appear automatically with selection preserved;
    # worktree-only edits neither reload the log nor cancel edit search.
    repo = make_watch_log_repo(os.path.join(root, "watch-log"))
    session = PtySession(["log", "--watch"], repo)
    try:
        check(session.read_until("watch tip commit"), "watch log loads")
        check(session.read_until("Live refresh enabled", timeout=6),
              "watch log shows enabled toast")
        session.drain(0.2)
        session.send("j")
        session.drain(0.2)
        session.send("/zzz")
        session.drain(0.2)
        with open(os.path.join(repo, "tracked.txt"), "a") as handle:
            handle.write("dirty worktree edit\n")
        session.drain(1.2)
        session.output = b""
        session.send("\r")
        check(session.read_until('No matches for "zzz"'),
              "worktree-only change does not reload log or cancel search edit")
        session.send("\x1b")
        session.drain(0.2)
        session.output = b""
        commit(repo, "watch external live commit", int(time.time()))
        check(session.read_until("watch external live commit", timeout=10),
              "external commit appears without r in watched log")
        session.output = b""
        session.send("m")
        check(session.read_until("watch middle commit", timeout=6),
              "log selection is preserved across watch refresh")
        session.send("\x1b")
        session.drain(0.2)
        # Baseline after the intentional external edits made above.
        before = repo_snapshot(repo)
        rc = session.quit()
        check(rc == 0, "watch log session exits cleanly")
        check(repo_snapshot(repo) == before,
              "watch log session leaves repository unchanged")
    finally:
        session.close()

    # (2) Status: a burst of worktree writes plus git add refreshes without
    # r and keeps the selected entry identity when rows shift.
    repo = make_watch_status_repo(os.path.join(root, "watch-status"))
    session = PtySession(["status", "--watch"], repo)
    try:
        check(session.read_until("z.txt"), "watch status loads")
        session.drain(0.2)
        session.send("j")
        session.drain(0.2)
        for i in range(3):
            with open(os.path.join(repo, "a.txt"), "a") as handle:
                handle.write("a burst %d\n" % i)
            with open(os.path.join(repo, "z.txt"), "a") as handle:
                handle.write("z burst %d\n" % i)
        with open(os.path.join(repo, "new.txt"), "w") as handle:
            handle.write("staged new file\n")
        git(repo, "add", "new.txt")
        check(session.read_until("new.txt", timeout=10),
              "status burst updates without r")
        session.drain(0.4)
        session.output = b""
        session.send("\r")
        check(session.read_until("a-unstaged-marker", timeout=8),
              "status selection identity is preserved across watch refresh")
        # Baseline after the intentional burst and git add above.
        before = repo_snapshot(repo)
        rc = session.quit()
        check(rc == 0, "watch status session exits cleanly")
        check(repo_snapshot(repo) == before,
              "watch status session leaves repository unchanged")
    finally:
        session.close()

    # (3) Diff: editing a tracked file refreshes the active patch without r.
    repo = make_watch_diff_repo(os.path.join(root, "watch-diff"))
    session = PtySession(["diff", "--watch"], repo, cols=100, lines=24)
    try:
        check(session.read_until("initial-unstaged-line"),
              "watch diff loads")
        session.output = b""
        with open(os.path.join(repo, "file.txt"), "a") as handle:
            handle.write("live-watch-marker\n")
        check(session.read_until("live-watch-marker", timeout=10),
              "diff patch updates without r in watch mode")
        # Baseline after the intentional edit above.
        before = repo_snapshot(repo)
        rc = session.quit()
        check(rc == 0, "watch diff session exits cleanly")
        check(repo_snapshot(repo) == before,
              "watch diff session leaves repository unchanged")
    finally:
        session.close()

    # (3b) Diff horizontal scroll survives a live refresh for the same file.
    repo = make_watch_hscroll_repo(os.path.join(root, "watch-diff-hscroll"))
    session = PtySession(["diff", "--watch"], repo, cols=100, lines=24)
    try:
        check(session.read_until("tail"), "hscroll diff loads")
        session.output = b""
        session.send("\x1b[C" * 16)
        check(session.read_until("HSCROLL-NEW", timeout=6, plain=True),
              "right arrow scrolls diff horizontally to the marker")
        session.output = b""
        live_line = "x" * 90 + "HSCROLL-LIVE\n"
        with open(os.path.join(repo, "file.txt"), "w") as handle:
            handle.write(live_line + "tail\n")
        check(session.read_until("HSCROLL-LIVE", timeout=10, plain=True),
              "diff horizontal offset is preserved across watch refresh")
        rc = session.quit()
        check(rc == 0, "hscroll watch session exits cleanly")
    finally:
        session.close()

    # (4) Unavailable notifications: visible warning, manual refresh works,
    # clean exit and repository state untouched.
    repo = make_watch_log_repo(os.path.join(root, "watch-unavailable"))
    session = PtySession(["log", "--watch"], repo,
                         env_extra={"PRETTYGIT_TEST_WATCH_UNAVAILABLE": "1"})
    try:
        check(session.read_until("Live refresh unavailable"),
              "unavailable watcher shows the fallback warning")
        check(session.read_until("press r to refresh"),
              "fallback warning mentions manual r")
        check(session.proc.poll() is None,
              "UI stays interactive when watcher is unavailable")
        commit(repo, "unavailable manual refresh commit", int(time.time()))
        session.output = b""
        session.send("r")
        check(session.read_until("unavailable manual refresh commit",
                                 timeout=8),
              "manual r still refreshes when watch is unavailable")
        before = repo_snapshot(repo)
        rc = session.quit()
        after = repo_snapshot(repo)
        check(rc == 0, "unavailable watch session exits cleanly")
        check(before == after,
              "unavailable watch session leaves repository unchanged")
    finally:
        session.close()

    # (5) Moving the repository root disables watching visibly and keeps the
    # UI usable for manual refresh/quit.
    repo = make_watch_log_repo(os.path.join(root, "watch-root-move"))
    moved = repo + "-moved"
    session = PtySession(["log", "--watch"], repo)
    try:
        check(session.read_until("watch tip commit"), "root-move log loads")
        os.rename(repo, moved)
        check(session.read_until("repository moved", timeout=8),
              "moving the repository root disables watching visibly")
        check(session.proc.poll() is None,
              "UI remains usable after the repository root moves")
        rc = session.quit()
        check(rc == 0, "root-move watch session exits cleanly")
    finally:
        session.close()


def make_watch_pruning_repo(path, ignore_entry, ignored_dir):
    os.makedirs(path)
    git(path, "init", "-q", "-b", "main", ".")
    with open(os.path.join(path, ".gitignore"), "w") as handle:
        handle.write(ignore_entry)
    with open(os.path.join(path, "base.txt"), "w") as handle:
        handle.write("base\n")
    git(path, "add", ".gitignore", "base.txt")
    commit(path, "watch pruning base", 1700000000)
    os.makedirs(os.path.join(path, ignored_dir))
    with open(os.path.join(path, ignored_dir, "seed.txt"), "w") as handle:
        handle.write("seed\n")
    return path


def test_watch_pruning(root):
    # (a) Churn inside a pruned ignored directory produces no refresh, and
    # a real worktree change afterwards still refreshes in one batch.
    repo = make_watch_pruning_repo(
        os.path.join(root, "watch-ignored-churn"),
        "ignored-dir/\n", "ignored-dir")
    with open(os.path.join(repo, "base.txt"), "a") as handle:
        handle.write("unstaged base marker\n")
    session = PtySession(["status", "--watch"], repo)
    try:
        check(session.read_until("base.txt"), "ignored-churn status loads")
        # An auto refresh cancels unconfirmed search editing, so keeping an
        # edit alive across ignored-directory churn proves no refresh ran.
        session.drain(0.2)
        session.send("/zzz")
        session.drain(0.2)
        for i in range(5):
            with open(os.path.join(repo, "ignored-dir", "churn-%d.txt" % i),
                      "w") as handle:
                handle.write("ignored churn %d\n" % i)
        with open(os.path.join(repo, "ignored-dir", "seed.txt"), "a") as handle:
            handle.write("more ignored churn\n")
        session.drain(1.1)
        session.output = b""
        session.send("\r")
        check(session.read_until(
                  'No matches for "zzz" in loaded status entries'),
              "churn inside an ignored directory produces no refresh")
        session.send("\x1b")
        session.drain(0.2)
        session.output = b""
        with open(os.path.join(repo, "visible-after-churn.txt"), "w") as handle:
            handle.write("visible\n")
        check(session.read_until("visible-after-churn.txt", timeout=10),
              "real worktree change still refreshes after ignored churn")
        rc = session.quit()
        check(rc == 0, "ignored-churn watch session exits cleanly")
    finally:
        session.close()

    # (b) A force-added file inside an ignored directory stops the pruning;
    # subsequent external modifications refresh status without r.
    repo = make_watch_pruning_repo(
        os.path.join(root, "watch-ignored-tracked"),
        "ignored-tracked/\n", "ignored-tracked")
    session = PtySession(["status", "--watch"], repo)
    try:
        check(session.read_until("Branch main"),
              "ignored-tracked status loads")
        with open(os.path.join(repo, "ignored-tracked", "inside.txt"),
                  "w") as handle:
            handle.write("inside base\n")
        git(repo, "add", "-f", "ignored-tracked/inside.txt")
        check(session.read_until("inside.txt", timeout=10),
              "force-added ignored file appears after index rebuild")
        # Wait past the trailing 500 ms debounce plus the refresh/revalidation
        # drain so the following modification can only be proved by the newly
        # installed watch, not by an earlier trailing batch.
        session.drain(1.2)
        session.output = b""
        with open(os.path.join(repo, "ignored-tracked", "inside.txt"),
                  "a") as handle:
            handle.write("modified tracked inside ignored dir\n")
        check(session.read_until("Unstaged changes", timeout=10),
              "tracked file inside ignored dir still refreshes status")
        session.send("G")
        session.drain(0.2)
        session.output = b""
        session.send("\r")
        check(session.read_until("modified tracked inside ignored dir",
                                 timeout=8),
              "tracked ignored-dir file's own diff content refreshes")
        rc = session.quit()
        check(rc == 0, "ignored-tracked watch session exits cleanly")
    finally:
        session.close()

    # (c) Editing .gitignore to un-ignore a directory rebuilds the filter,
    # and a later modification inside that directory refreshes status.
    repo = make_watch_pruning_repo(
        os.path.join(root, "watch-unignore"),
        "unignore-dir/\n", "unignore-dir")
    session = PtySession(["status", "--watch"], repo)
    try:
        check(session.read_until("Branch main"),
              "unignore status loads")
        # Let the startup toast expire so a later redraw is unambiguous.
        session.drain(2.4)
        with open(os.path.join(repo, ".gitignore"), "w") as handle:
            handle.write("# unignore-dir is no longer ignored\n")
        check(session.read_until("unignore-dir", timeout=10),
              "un-ignored directory appears after .gitignore rebuild")
        # The modified .gitignore stays as the only status entry once the
        # single untracked file is removed; removing it inside the un-ignored
        # directory must be observed after the filter rebuild. Wait past the
        # trailing 500 ms debounce plus drain so no earlier batch can satisfy
        # this check.
        session.drain(1.2)
        session.output = b""
        os.remove(os.path.join(repo, "unignore-dir", "seed.txt"))
        removed_output = session.drain(1.2)
        check(removed_output != b"" and b"unignore-dir" not in removed_output,
              "change in un-ignored directory refreshes status")
        rc = session.quit()
        check(rc == 0, "unignore watch session exits cleanly")
    finally:
        session.close()


def test_watch_ignored_prefixes(root):
    repo = os.path.join(root, "watch-ignored-prefixes")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    with open(os.path.join(repo, ".gitignore"), "w") as handle:
        handle.write("out/\nout-old/\n")
    with open(os.path.join(repo, "base.txt"), "w") as handle:
        handle.write("base\n")
    git(repo, "add", ".gitignore", "base.txt")
    commit(repo, "ignored prefix base", 1700000000)
    os.makedirs(os.path.join(repo, "out"))
    os.makedirs(os.path.join(repo, "out-old"))
    with open(os.path.join(repo, "out", "seed.txt"), "w") as handle:
        handle.write("seed\n")
    with open(os.path.join(repo, "out-old", "seed.txt"), "w") as handle:
        handle.write("seed-old\n")
    with open(os.path.join(repo, "base.txt"), "a") as handle:
        handle.write("unstaged base marker\n")
    session = PtySession(["status", "--watch"], repo)
    try:
        check(session.read_until("base.txt"),
              "ignored-prefix status loads")
        session.drain(2.4)  # let the watch toast expire
        session.output = b""
        session.send("/zzz")
        session.drain(0.2)
        os.makedirs(os.path.join(repo, "out", "nested"), exist_ok=True)
        for index in range(4):
            with open(os.path.join(repo, "out", "nested",
                                   "churn-%d.txt" % index), "w") as handle:
                handle.write("churn %d\n" % index)
            with open(os.path.join(repo, "out-old", "churn-%d.txt" % index),
                      "w") as handle:
                handle.write("old churn %d\n" % index)
        session.drain(1.1)
        session.output = b""
        session.send("\r")
        check(session.read_until('No matches for "zzz" in loaded status entries'),
              "churn under out/ and out-old/ causes no refresh")
        session.send("\x1b")
        session.drain(0.2)
        session.output = b""
        started = time.monotonic()
        with open(os.path.join(repo, "trigger.txt"), "w") as handle:
            handle.write("trigger\n")
        time.sleep(0.35)
        with open(os.path.join(repo, "out", "nested", "late.txt"), "w") as handle:
            handle.write("late\n")
        with open(os.path.join(repo, "out-old", "late.txt"), "w") as handle:
            handle.write("late-old\n")
        found = session.read_until("trigger.txt", timeout=4.0)
        elapsed = time.monotonic() - started
        check(found, "real change refreshes after filtered prefix churn")
        check(elapsed < 0.75,
              "filtered ignored-prefix events do not shift refresh deadline"
              " (%.2f s)" % elapsed)
        before_quit = repo_snapshot(repo)
        rc = session.quit()
        check(rc == 0, "ignored-prefix watch session exits cleanly")
        check(before_quit == repo_snapshot(repo),
              "ignored-prefix watch session leaves repository unchanged")
    finally:
        session.close()


def test_watch_extras(root):
    # Dirty inactive view reloads on switch without r.
    repo = os.path.join(root, "watch-dirty-switch")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    with open(os.path.join(repo, "base.txt"), "w") as handle:
        handle.write("base\n")
    git(repo, "add", "base.txt")
    commit(repo, "watch dirty switch base", 1700000000)
    session = PtySession(["status", "--watch"], repo)
    try:
        check(session.read_until("Branch main"),
              "dirty-switch status loads")
        session.send("1")
        check(session.read_until("watch dirty switch base"),
              "switches to log view")
        session.drain(0.2)
        with open(os.path.join(repo, "dirty-while-log.txt"), "w") as handle:
            handle.write("created while log active\n")
        session.drain(1.4)
        session.output = b""
        session.send("2")
        check(session.read_until("dirty-while-log.txt", timeout=6),
              "dirty inactive status view reloads on switch without r")
        rc = session.quit()
        check(rc == 0, "dirty-switch watch session exits cleanly")
    finally:
        session.close()

    # Worktree *.lock files are not filtered as git metadata locks.
    repo = os.path.join(root, "watch-lock")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    with open(os.path.join(repo, "Cargo.lock"), "w") as handle:
        handle.write("version = 1\n")
    git(repo, "add", "Cargo.lock")
    commit(repo, "watch lock base", 1700000000)
    session = PtySession(["status", "--watch"], repo)
    try:
        check(session.read_until("Branch main"), "lock status loads")
        with open(os.path.join(repo, "Cargo.lock"), "a") as handle:
            handle.write("changed = true\n")
        check(session.read_until("Cargo.lock", timeout=8),
              "worktree Cargo.lock change refreshes status")
        rc = session.quit()
        check(rc == 0, "lock watch session exits cleanly")
    finally:
        session.close()


def make_subdir_path_repo(path):
    os.makedirs(os.path.join(path, "sub"))
    with open(os.path.join(path, "x.c"), "w") as h:
        h.write("ROOT_BASE_ONLY\n")
    with open(os.path.join(path, "sub", "x.c"), "w") as h:
        h.write("SUB_BASE_ONLY\n")
    git(path, "init", "-q", "-b", "main", ".")
    git(path, "add", "x.c", "sub/x.c")
    git(path, "commit", "-q", "-m", "base")
    with open(os.path.join(path, "x.c"), "w") as h:
        h.write("ROOT_BASE_ONLY\nROOT_STAGED_ONLY\n")
    with open(os.path.join(path, "sub", "x.c"), "w") as h:
        h.write("SUB_BASE_ONLY\nSUB_STAGED_ONLY\n")
    git(path, "add", "x.c", "sub/x.c")
    with open(os.path.join(path, "x.c"), "a") as h:
        h.write("ROOT_UNSTAGED_ONLY\n")
    with open(os.path.join(path, "sub", "x.c"), "a") as h:
        h.write("SUB_UNSTAGED_ONLY\n")
    with open(os.path.join(path, "untracked.c"), "w") as h:
        h.write("ROOT_UNTRACKED_ONLY\n")
    with open(os.path.join(path, "sub", "untracked.c"), "w") as h:
        h.write("SUB_UNTRACKED_ONLY\n")
    return path


def test_subdir_path_base(root):
    repo = make_subdir_path_repo(os.path.join(root, "subdir-path-repo"))
    before = repo_snapshot(repo)

    def expect_screen(session, present, absent, label):
        plain = repaint_screen(session)
        check(present.encode() in plain and
              all(name.encode() not in plain for name in absent),
              label)

    for where, cwd in (("root", repo), ("sub", os.path.join(repo, "sub"))):
        # Unstaged diff: tracked and untracked names are rooted consistently.
        session = PtySession(["diff"], cwd, cols=110, lines=24)
        try:
            check(session.read_until("Files (4)"),
                  "diff from %s lists both same-named files and untracked" % where)
            session.output = b""
            session.send("/sub/x.c\r")
            check(session.read_until("SUB_UNSTAGED_ONLY"),
                  "unstaged sub/x.c patch follows %s cwd" % where)
            expect_screen(session, "SUB_UNSTAGED_ONLY",
                          ["ROOT_UNSTAGED_ONLY"],
                          "unstaged sub/x.c has only its content (%s)" % where)
            session.output = b""
            session.send("\x1b")
            session.drain(0.2)
            session.output = b""
            session.send("/sub/untracked.c\r")
            check(session.read_until("SUB_UNTRACKED_ONLY"),
                  "untracked sub preview resolves from %s cwd" % where)
            expect_screen(session, "SUB_UNTRACKED_ONLY",
                          ["ROOT_UNTRACKED_ONLY"],
                          "untracked sub preview hides root content (%s)" % where)
            session.output = b""
            session.send("\x1b")
            session.drain(0.2)
            session.output = b""
            session.send("G")
            check(session.read_until("ROOT_UNSTAGED_ONLY"),
                  "unstaged root x.c opens by selection (%s)" % where)
            expect_screen(session, "ROOT_UNSTAGED_ONLY",
                          ["SUB_UNSTAGED_ONLY"],
                          "unstaged root x.c has only root content (%s)" % where)
            session.output = b""
            session.send("/untracked.c\r")
            check(session.read_until("SUB_UNTRACKED_ONLY"),
                  "untracked search selects nested preview first (%s)" % where)
            session.output = b""
            session.send("n")
            check(session.read_until("ROOT_UNTRACKED_ONLY"),
                  "next untracked match selects root preview (%s)" % where)
            expect_screen(session, "ROOT_UNTRACKED_ONLY",
                          ["SUB_UNTRACKED_ONLY"],
                          "untracked root preview hides sub content (%s)" % where)
            check(session.quit() == 0,
                  "unstaged subdir diff session exits cleanly (%s)" % where)
        finally:
            session.close()

        # Staged diff: initial selection is sub/x.c, G selects root x.c.
        session = PtySession(["diff", "--staged"], cwd, cols=110, lines=24)
        try:
            check(session.read_until("SUB_STAGED_ONLY"),
                  "staged diff initial sub/x.c patch (%s)" % where)
            expect_screen(session, "SUB_STAGED_ONLY",
                          ["ROOT_STAGED_ONLY"],
                          "staged sub/x.c has only its content (%s)" % where)
            session.output = b""
            session.send("G")
            check(session.read_until("ROOT_STAGED_ONLY"),
                  "staged root x.c patch (%s)" % where)
            expect_screen(session, "ROOT_STAGED_ONLY",
                          ["SUB_STAGED_ONLY"],
                          "staged root x.c has only root content (%s)" % where)
            check(session.quit() == 0,
                  "staged subdir diff session exits cleanly (%s)" % where)
        finally:
            session.close()

        # User pathspecs keep their current-directory meaning.
        expected = (("ROOT_STAGED_ONLY", "SUB_STAGED_ONLY") if where == "root"
                    else ("SUB_STAGED_ONLY", "ROOT_STAGED_ONLY"))
        session = PtySession(["diff", "--staged", "--", "x.c"], cwd,
                             cols=110, lines=24)
        try:
            check(session.read_until("Files (1)"),
                  "--staged -- x.c filters relative to %s" % where)
            check(session.read_until(expected[0]),
                  "--staged -- x.c opens the %s x.c (%s)" % (where, where))
            expect_screen(session, expected[0], [expected[1]],
                          "--staged -- x.c patch base is %s-dependent" % where)
            check(session.quit() == 0,
                  "filtered staged subdir session exits cleanly (%s)" % where)
        finally:
            session.close()

        expected = (("ROOT_UNSTAGED_ONLY", "SUB_UNSTAGED_ONLY") if where == "root"
                    else ("SUB_UNSTAGED_ONLY", "ROOT_UNSTAGED_ONLY"))
        session = PtySession(["diff", "--", "x.c"], cwd, cols=110, lines=24)
        try:
            check(session.read_until("Files (1)"),
                  "-- x.c filters relative to %s" % where)
            check(session.read_until(expected[0]),
                  "-- x.c opens the %s x.c" % where)
            expect_screen(session, expected[0], [expected[1]],
                          "-- x.c patch base is %s-dependent" % where)
            check(session.quit() == 0,
                  "filtered unstaged subdir session exits cleanly (%s)" % where)
        finally:
            session.close()

        # Status selection by exact root-relative path, including untracked.
        session = PtySession(["status"], cwd, cols=100, lines=24)
        try:
            check(session.read_until("Staged changes"),
                  "status from %s loads" % where)
            session.send("j")  # staged sub/x.c
            session.drain(0.2)
            session.output = b""
            session.send("\r")
            check(session.read_until("SUB_STAGED_ONLY"),
                  "status staged sub/x.c opens from %s" % where)
            expect_screen(session, "SUB_STAGED_ONLY",
                          ["ROOT_STAGED_ONLY"],
                          "status staged sub/x.c patch (%s)" % where)
            session.output = b""
            session.send("2")
            check(session.read_until("Staged changes"),
                  "back to status from staged sub/x.c (%s)" % where)
            session.send("j")  # staged root x.c
            session.drain(0.2)
            session.output = b""
            session.send("\r")
            check(session.read_until("ROOT_STAGED_ONLY"),
                  "status staged root x.c opens from %s" % where)
            expect_screen(session, "ROOT_STAGED_ONLY",
                          ["SUB_STAGED_ONLY"],
                          "status staged root x.c patch (%s)" % where)
            session.output = b""
            session.send("2")
            check(session.read_until("Staged changes"),
                  "back to status from staged root x.c (%s)" % where)
            session.send("G")  # untracked root untracked.c
            session.drain(0.2)
            session.output = b""
            session.send("\r")
            check(session.read_until("ROOT_UNTRACKED_ONLY"),
                  "status untracked root.c opens from %s" % where)
            expect_screen(session, "ROOT_UNTRACKED_ONLY",
                          ["SUB_UNTRACKED_ONLY"],
                          "status untracked root preview (%s)" % where)
            session.output = b""
            session.send("2")
            check(session.read_until("Staged changes"),
                  "back to status from untracked root (%s)" % where)
            session.send("k")  # untracked sub/untracked.c
            session.drain(0.2)
            session.output = b""
            session.send("\r")
            check(session.read_until("SUB_UNTRACKED_ONLY"),
                  "status untracked sub/untracked.c opens from %s" % where)
            expect_screen(session, "SUB_UNTRACKED_ONLY",
                          ["ROOT_UNTRACKED_ONLY"],
                          "status untracked sub preview (%s)" % where)
            session.output = b""
            session.send("2")
            check(session.read_until("Staged changes"),
                  "back to status from untracked sub (%s)" % where)
            session.send("\x1b[H")  # Home -> staged header
            session.send("jjjjj")  # -> unstaged root x.c
            session.drain(0.2)
            session.output = b""
            session.send("\r")
            check(session.read_until("ROOT_UNSTAGED_ONLY"),
                  "status unstaged root x.c opens from %s" % where)
            expect_screen(session, "ROOT_UNSTAGED_ONLY",
                          ["SUB_UNSTAGED_ONLY"],
                          "status unstaged root patch (%s)" % where)
            session.output = b""
            session.send("2")
            check(session.read_until("Staged changes"),
                  "back to status from unstaged root (%s)" % where)
            session.send("k")  # unstaged sub/x.c
            session.drain(0.2)
            session.output = b""
            session.send("\r")
            check(session.read_until("SUB_UNSTAGED_ONLY"),
                  "status unstaged sub/x.c opens from %s" % where)
            expect_screen(session, "SUB_UNSTAGED_ONLY",
                          ["ROOT_UNSTAGED_ONLY"],
                          "status unstaged sub patch (%s)" % where)
            check(session.quit() == 0,
                  "status subdir session exits cleanly (%s)" % where)
        finally:
            session.close()

        # Inspector root commit lists and patches both files by root path.
        session = PtySession(["show", "HEAD"], cwd, cols=110, lines=24)
        try:
            check(session.read_until("SUB_BASE_ONLY"),
                  "inspector initial sub/x.c patch from %s" % where)
            expect_screen(session, "SUB_BASE_ONLY", ["ROOT_BASE_ONLY"],
                          "inspector sub/x.c patch (%s)" % where)
            session.output = b""
            session.send("\t")
            session.send("G")
            check(session.read_until("ROOT_BASE_ONLY"),
                  "inspector root x.c patch from %s" % where)
            expect_screen(session, "ROOT_BASE_ONLY", ["SUB_BASE_ONLY"],
                          "inspector root x.c patch (%s)" % where)
            check(session.quit() == 0,
                  "inspector subdir session exits cleanly (%s)" % where)
        finally:
            session.close()

    check(repo_snapshot(repo) == before,
          "subdirectory path scenarios are read-only")


def make_fake_git_shim(root, name):
    base = os.path.join(root, "fakegit-" + name)
    bin_dir = os.path.join(base, "bin")
    state = os.path.join(base, "state")
    os.makedirs(bin_dir)
    os.makedirs(state)
    real_git = shutil.which("git")
    script = os.path.join(bin_dir, "git")
    with open(script, "w", encoding="utf-8") as handle:
        handle.write(
            "#!/bin/sh\n"
            "state=%s\n"
            "name_status=0\n"
            "patch=0\n"
            "for arg in \"$@\"; do\n"
            "  case \"$arg\" in\n"
            "    --name-status) name_status=1 ;;\n"
            "    -U3) patch=1 ;;\n"
            "  esac\n"
            "done\n"
            "if [ \"$name_status\" = 1 ] && "
            "[ -e \"$state/fail-name-status\" ]; then\n"
            "  echo 'fake name-status failure' >&2\n"
            "  exit 42\n"
            "fi\n"
            "if [ \"$patch\" = 1 ] && [ -e \"$state/delay-patch\" ]; then\n"
            "  : > \"$state/patch-started\"\n"
            "  sleep 3\n"
            "fi\n"
            "exec %s \"$@\"\n"
            % (shlex.quote(state), shlex.quote(real_git))
        )
    os.chmod(script, 0o755)
    path = bin_dir + os.pathsep + os.environ.get("PATH", "")
    return {"PATH": path}, state


def wait_for_file(path, timeout=3.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(path):
            return True
        time.sleep(0.02)
    return False


def make_slow_git_shim(root, name):
    """A fast shell git wrapper that silently delays patch requests while
    state/slow exists and logs each patch request PID and target."""
    base = os.path.join(root, "slowgit-" + name)
    bin_dir = os.path.join(base, "bin")
    state = os.path.join(base, "state")
    os.makedirs(bin_dir)
    os.makedirs(state)
    real_git = shutil.which("git")
    script = os.path.join(bin_dir, "git")
    lines = [
        "#!/bin/sh",
        "state=" + shlex.quote(state),
        "patch=0",
        'for a in "$@"; do',
        '  [ "$a" = "-U3" ] && patch=1',
        "done",
        'if [ "$patch" = 1 ]; then',
        '  target=""',
        '  for a in "$@"; do',
        '    case "$a" in',
        '      *.txt) name=${a##*)}; target=${name##*/} ;;',
        "    esac",
        "  done",
        "  printf '%s %s\\n' \"$$\" \"$target\" >> \"$state/starts\"",
        '  if [ -e "$state/slow" ]; then exec sleep 30; fi',
        "fi",
        'exec ' + shlex.quote(real_git) + ' "$@"',
    ]
    with open(script, "w", encoding="utf-8") as handle:
        handle.write("\n".join(lines) + "\n")
    os.chmod(script, 0o755)
    path = bin_dir + os.pathsep + os.environ.get("PATH", "")
    return {"PATH": path}, state, bin_dir


def test_stale_patch_selection(root):
    repo = os.path.join(root, "stale-selection-repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    with open(os.path.join(repo, "a.txt"), "w") as h:
        h.write("a base\n")
    with open(os.path.join(repo, "b.txt"), "w") as h:
        h.write("b base\n")
    git(repo, "add", "a.txt", "b.txt")
    git(repo, "commit", "-q", "-m", "base")
    with open(os.path.join(repo, "a.txt"), "a") as h:
        h.write("ALPHA_ONLY_A\n")
    with open(os.path.join(repo, "b.txt"), "a") as h:
        h.write("BETA_ONLY_B\n")

    env, state = make_fake_git_shim(root, "stale-selection")
    delay = os.path.join(state, "delay-patch")
    started = os.path.join(state, "patch-started")
    fail = os.path.join(state, "fail-name-status")
    session = PtySession(["diff"], repo, cols=100, lines=24, env_extra=env)
    try:
        check(session.read_until("ALPHA_ONLY_A"),
              "stale selection: initial A patch loads")
        session.output = b""
        open(delay, "w").close()
        session.send("j")
        check(session.read_until("Loading diff for b.txt"),
              "stale selection: delayed B shows loading")
        check(wait_for_file(started),
              "stale selection: delayed B patch request started")
        open(fail, "w").close()
        session.send("r")
        check(session.read_until("fake name-status failure"),
              "stale selection: refresh failure cause is visible")
        plain = repaint_screen(session)
        check(b"ALPHA_ONLY_A" not in plain,
              "stale selection: A is not shown under B after failed refresh")
        check(b"fake name-status failure" in plain,
              "stale selection: metadata failure remains on screen")
        os.unlink(fail)
        os.unlink(delay)
        session.output = b""
        session.send("r")
        check(session.read_until("BETA_ONLY_B"),
              "stale selection: retry refresh loads B")
        plain = repaint_screen(session)
        check(b"BETA_ONLY_B" in plain and b"ALPHA_ONLY_A" not in plain,
              "stale selection: B replaces A after retry")
        check(session.quit() == 0,
              "stale selection session exits cleanly")
    finally:
        session.close()

    # Changing comparison on the same path (staged -> unstaged) must also
    # invalidate the old patch, including when metadata reload fails.
    repo2 = os.path.join(root, "stale-comparison-repo")
    os.makedirs(repo2)
    git(repo2, "init", "-q", "-b", "main", ".")
    with open(os.path.join(repo2, "same.txt"), "w") as h:
        h.write("BASE1_UNIQUE_OLD\nbase2\n")
    git(repo2, "add", "same.txt")
    git(repo2, "commit", "-q", "-m", "base")
    with open(os.path.join(repo2, "same.txt"), "w") as h:
        h.write("STAGED1_LINE\nbase2\n")
    git(repo2, "add", "same.txt")
    with open(os.path.join(repo2, "same.txt"), "w") as h:
        h.write("STAGED1_LINE\nUNSTAGED2_UNIQUE_NEW\n")

    env2, state2 = make_fake_git_shim(root, "stale-comparison")
    delay2 = os.path.join(state2, "delay-patch")
    started2 = os.path.join(state2, "patch-started")
    fail2 = os.path.join(state2, "fail-name-status")
    session = PtySession(["status"], repo2, cols=100, lines=24,
                         env_extra=env2)
    try:
        check(session.read_until("Staged changes"),
              "stale comparison: status loads")
        session.send("j")  # staged same.txt
        session.drain(0.2)
        session.output = b""
        session.send("\r")
        check(session.read_until("BASE1_UNIQUE_OLD"),
              "stale comparison: staged patch A loads")
        plain = repaint_screen(session)
        check(b"BASE1_UNIQUE_OLD" in plain and
              b"UNSTAGED2_UNIQUE_NEW" not in plain,
              "stale comparison: staged comparison shows staged content")
        session.output = b""
        session.send("2")
        check(session.read_until("Staged changes"),
              "stale comparison: back to status")
        open(delay2, "w").close()
        session.send("G")  # unstaged entry for the same path
        session.drain(0.2)
        session.output = b""
        session.send("\r")
        check(session.read_until("Loading diff for same.txt"),
              "stale comparison: delayed unstaged patch shows loading")
        check(wait_for_file(started2),
              "stale comparison: delayed unstaged patch started")
        open(fail2, "w").close()
        session.send("r")
        check(session.read_until("fake name-status failure"),
              "stale comparison: refresh failure cause is visible")
        plain = repaint_screen(session)
        check(b"BASE1_UNIQUE_OLD" not in plain,
              "stale comparison: old staged patch absent under unstaged")
        check(b"fake name-status failure" in plain,
              "stale comparison: failure cause remains visible")
        os.unlink(fail2)
        os.unlink(delay2)
        session.output = b""
        session.send("r")
        check(session.read_until("UNSTAGED2_UNIQUE_NEW"),
              "stale comparison: retry loads unstaged patch")
        plain = repaint_screen(session)
        check(b"UNSTAGED2_UNIQUE_NEW" in plain and
              b"BASE1_UNIQUE_OLD" not in plain,
              "stale comparison: unstaged patch replaces staged content")

        # Comparison change whose metadata reload fails must not leave the
        # previous comparison's patch reachable from the diff view.
        session.output = b""
        session.send("2")
        check(session.read_until("Staged changes"),
              "stale comparison: back to status for retry test")
        session.send("\x1b[H")  # staged header
        session.send("j")  # staged same.txt
        session.drain(0.2)
        session.output = b""
        session.send("\r")
        check(session.read_until("BASE1_UNIQUE_OLD"),
              "stale comparison: staged patch reloads for metadata failure")
        session.output = b""
        session.send("2")
        check(session.read_until("Staged changes"),
              "stale comparison: back to status before failing switch")
        open(fail2, "w").close()
        session.send("G")  # unstaged same.txt
        session.drain(0.2)
        session.output = b""
        session.send("\r")
        check(session.read_until("fake name-status failure"),
              "stale comparison: failed comparison switch reports cause")
        session.output = b""
        session.send("3")
        session.drain(0.4)
        plain = repaint_screen(session)
        check(b"fake name-status failure" in plain,
              "stale comparison: switching to diff retries and fails visibly")
        check(b"BASE1_UNIQUE_OLD" not in plain,
              "stale comparison: old comparison patch not shown on failed switch")
        check(b"Staged changes" in plain,
              "stale comparison: failed switch stays in status view")
        os.unlink(fail2)
        session.output = b""
        session.send("\r")
        check(session.read_until("UNSTAGED2_UNIQUE_NEW"),
              "stale comparison: retry after comparison failure loads unstaged patch")
        check(session.quit() == 0,
              "stale comparison session exits cleanly")
    finally:
        session.close()


def test_patch_cancellation(root):
    repo = os.path.join(root, "cancel-repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    for name in ("a.txt", "b.txt", "c.txt"):
        with open(os.path.join(repo, name), "w") as handle:
            handle.write(name + " base\n")
    git(repo, "add", "a.txt", "b.txt", "c.txt")
    commit(repo, "cancel base", 1700000000)
    for name, marker in (("a.txt", "A_PATCH_MARKER"),
                         ("b.txt", "B_PATCH_MARKER"),
                         ("c.txt", "C_PATCH_MARKER")):
        with open(os.path.join(repo, name), "a") as handle:
            handle.write(name + " changed " + marker + "\n")

    env, state, bin_dir = make_slow_git_shim(root, "cancel")
    slow = os.path.join(state, "slow")
    starts = os.path.join(state, "starts")

    def read_starts():
        entries = []
        try:
            with open(starts, "r", encoding="utf-8") as handle:
                for line in handle:
                    parts = line.split()
                    if len(parts) == 2 and parts[0].isdigit():
                        entries.append((int(parts[0]), parts[1]))
        except FileNotFoundError:
            pass
        return entries

    def wait_start_count(target, previous, timeout=4.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            entries = read_starts()
            if sum(1 for _, name in entries if name == target) > previous:
                return entries
            time.sleep(0.01)
        return read_starts()

    def pid_alive(pid):
        result = subprocess.run(["ps", "-o", "pid=", "-p", str(pid)],
                                capture_output=True, text=True, timeout=10)
        return bool(result.stdout.strip())

    def shim_processes():
        result = subprocess.run(["ps", "-axo", "pid=,command="],
                                capture_output=True, text=True, timeout=10)
        return [line for line in result.stdout.splitlines()
                if bin_dir in line and "ps -axo" not in line]

    def wait_any(session, timeout=2.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            ready, _, _ = select.select([session.master], [], [], 0.05)
            if ready:
                try:
                    data = os.read(session.master, 65536)
                except OSError:
                    return False
                if data:
                    session.output += data
                    return True
        return False

    def quiet_drain(session, quiet=0.004, cap=0.1):
        deadline = time.monotonic() + cap
        last = time.monotonic()
        while time.monotonic() < deadline:
            ready, _, _ = select.select([session.master], [], [], quiet)
            if not ready:
                if time.monotonic() - last >= quiet:
                    return
                continue
            try:
                data = os.read(session.master, 65536)
            except OSError:
                return
            if not data:
                return
            session.output += data
            last = time.monotonic()

    session = PtySession(["diff"], repo, cols=100, lines=24, env_extra=env)
    try:
        check(session.read_until("A_PATCH_MARKER"),
              "cancel: initial a.txt patch loads")
        session.drain(0.15)
        open(slow, "w").close()

        # Start a slow b.txt request, then measure alternating cancellations
        # while Git stays silent.
        previous = sum(1 for _, name in read_starts() if name == "b.txt")
        session.send("j")
        check(session.read_until("Loading diff for b.txt"),
              "cancel: slow b.txt request shows loading")
        entries = wait_start_count("b.txt", previous)
        check(sum(1 for _, name in entries if name == "b.txt") > previous,
              "cancel: slow b.txt shim starts")
        time.sleep(0.01)
        quiet_drain(session, quiet=0.002, cap=0.03)

        samples = []
        target = "a.txt"
        key = "k"
        for index in range(6):
            previous = sum(1 for _, name in read_starts() if name == target)
            started = time.monotonic()
            session.send(key)
            got_output = wait_any(session)
            elapsed = (time.monotonic() - started) * 1000.0
            entries = wait_start_count(target, previous)
            advanced = sum(1 for _, name in entries
                           if name == target) > previous
            check(got_output and advanced,
                  "cancel: selection step %d reached %s" % (index, target))
            samples.append(elapsed)
            target = "b.txt" if target == "a.txt" else "a.txt"
            key = "j" if target == "b.txt" else "k"
            time.sleep(0.01)
            quiet_drain(session, quiet=0.002, cap=0.03)
        ordered = sorted(samples)
        median_ms = ordered[len(ordered) // 2]
        check(median_ms < 50.0,
              "cancel: silent-Git selection latency median %.1f ms (< 50 ms)"
              % median_ms)
        session.drain(0.1)

        # A -> B -> C -> A: latest selection wins and earlier work is gone.
        before_a = sum(1 for _, name in read_starts() if name == "a.txt")
        session.send("\x1b[H")  # b.txt -> a.txt (slow)
        entries = wait_start_count("a.txt", before_a)
        check(sum(1 for _, name in entries if name == "a.txt") > before_a,
              "cancel: sequence returns to a.txt before B")
        before_b = sum(1 for _, name in entries if name == "b.txt")
        session.send("j")  # a.txt -> b.txt (slow)
        entries = wait_start_count("b.txt", before_b)
        check(sum(1 for _, name in entries if name == "b.txt") > before_b,
              "cancel: A to B starts b.txt")
        before_c = sum(1 for _, name in entries if name == "c.txt")
        session.send("j")  # b.txt -> c.txt (slow, cancels b.txt)
        entries = wait_start_count("c.txt", before_c)
        check(sum(1 for _, name in entries if name == "c.txt") > before_c,
              "cancel: B to C starts c.txt")
        if os.path.exists(slow):
            os.unlink(slow)
        before_a = sum(1 for _, name in entries if name == "a.txt")
        session.send("\x1b[H")  # c.txt -> a.txt (fast, cancels c.txt)
        entries = wait_start_count("a.txt", before_a)
        check(sum(1 for _, name in entries if name == "a.txt") > before_a,
              "cancel: C to A starts a.txt")
        session.drain(0.4)
        plain = repaint_screen(session)
        check(b"A_PATCH_MARKER" in plain and
              b"B_PATCH_MARKER" not in plain and
              b"C_PATCH_MARKER" not in plain,
              "cancel: only the latest A selection is shown")
        session.drain(0.2)
        plain = repaint_screen(session)
        check(b"A_PATCH_MARKER" in plain and
              b"B_PATCH_MARKER" not in plain and
              b"C_PATCH_MARKER" not in plain,
              "cancel: no late B/C result arrives")

        # Refresh during a slow load cancels it and starts a fresh request.
        open(slow, "w").close()
        before_b = sum(1 for _, name in read_starts() if name == "b.txt")
        session.send("j")  # a.txt -> b.txt slow
        entries = wait_start_count("b.txt", before_b)
        check(sum(1 for _, name in entries if name == "b.txt") > before_b,
              "cancel: pre-refresh b.txt request starts")
        first_b_pid = [pid for pid, name in entries if name == "b.txt"][-1]
        session.drain(0.05)
        before_b = sum(1 for _, name in entries if name == "b.txt")
        session.send("r")
        entries = wait_start_count("b.txt", before_b)
        check(sum(1 for _, name in entries if name == "b.txt") > before_b,
              "cancel: refresh during load restarts b.txt")
        if os.path.exists(slow):
            os.unlink(slow)
        session.drain(0.2)
        check(not pid_alive(first_b_pid),
              "cancel: refresh cancels the previous b.txt child")
        session.output = b""
        session.send("r")
        check(session.read_until("B_PATCH_MARKER", timeout=8),
              "cancel: retry after refresh loads b.txt")
        session.drain(0.3)
        plain = repaint_screen(session)
        check(b"B_PATCH_MARKER" in plain and b"A_PATCH_MARKER" not in plain,
              "cancel: refreshed selection shows only b.txt")
        entries = read_starts()
        slow_pids = [pid for pid, _ in entries]
        deadline = time.time() + 1.0
        while time.time() < deadline and any(pid_alive(pid)
                                             for pid in slow_pids):
            time.sleep(0.02)
        check(not any(pid_alive(pid) for pid in slow_pids),
              "cancel: canceled patch children are reaped")
        check(not shim_processes(),
              "cancel: no lingering shim/git processes after cancellations")

        # Exit during a silent load: clean exit, child reaped.
        open(slow, "w").close()
        before_c = sum(1 for _, name in read_starts() if name == "c.txt")
        session.send("j")  # b.txt -> c.txt slow
        entries = wait_start_count("c.txt", before_c)
        check(sum(1 for _, name in entries if name == "c.txt") > before_c,
              "cancel: slow c.txt starts before quit")
        exit_started = time.monotonic()
        rc = session.quit()
        check(rc == 0, "cancel: quit during load exits cleanly")
        check(time.monotonic() - exit_started < 2.0,
              "cancel: quit during load does not wait for Git")
        session.drain(0.05)
        entries = read_starts()
        deadline = time.time() + 1.0
        while time.time() < deadline and any(pid_alive(pid)
                                             for pid, _ in entries):
            time.sleep(0.02)
        check(not any(pid_alive(pid) for pid, _ in entries),
              "cancel: quit during load reaps child processes")
        check(not shim_processes(),
              "cancel: no lingering git processes after quit")
    finally:
        session.close()


def test_untracked_symlinks(root):
    outside = os.path.join(root, "outside-marker")
    os.makedirs(os.path.join(outside, "target-dir"))
    with open(os.path.join(outside, "target-file.txt"), "w") as h:
        h.write("OUTSIDE_FILE_SECRET_MARKER\n")
    with open(os.path.join(outside, "target-dir",
                           "OUTSIDE_DIR_CHILD_SECRET.txt"), "w") as h:
        h.write("OUTSIDE_DIR_CONTENT_SECRET\n")
    repo = os.path.join(root, "symlink-repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main", ".")
    with open(os.path.join(repo, "base.txt"), "w") as h:
        h.write("base\n")
    git(repo, "add", "base.txt")
    git(repo, "commit", "-q", "-m", "base")

    file_target = "../outside-marker/target-file.txt"
    dir_target = "../outside-marker/target-dir"
    missing_target = "../outside-marker/MISSING_TARGET_NAME.txt"
    control_target = "control-\x1b[31m-\n-TAIL"
    os.symlink(file_target, os.path.join(repo, "link-file"))
    os.symlink(dir_target, os.path.join(repo, "link-dir"))
    os.symlink(missing_target, os.path.join(repo, "link-missing"))
    os.symlink(control_target, os.path.join(repo, "link-control"))
    with open(os.path.join(repo, "regular.txt"), "w") as h:
        h.write("REGULAR_UNTRACKED_TEXT\n")
    with open(os.path.join(repo, "binary.bin"), "wb") as h:
        h.write(b"\x00\x01BINARY_SECRET")
    before = repo_snapshot(repo)

    session = PtySession(["diff"], repo, cols=110, lines=24)
    try:
        check(session.read_until("Files (6)"),
              "symlink diff lists untracked links and regular files")

        session.output = b""
        session.send("/link-file\r")
        check(session.read_until("new file mode 120000"),
              "untracked file symlink is shown as a symlink")
        check(session.read_until(file_target),
              "untracked file symlink shows its destination path")
        plain = repaint_screen(session)
        check(file_target.encode() in plain,
              "file symlink destination remains visible on screen")
        check(b"OUTSIDE_FILE_SECRET_MARKER" not in plain,
              "file symlink never shows target content")

        session.output = b""
        session.send("\x1b")
        session.drain(0.2)
        session.output = b""
        session.send("/link-dir\r")
        check(session.read_until(dir_target),
              "untracked directory symlink shows its destination path")
        plain = repaint_screen(session)
        check(dir_target.encode() in plain,
              "directory symlink destination remains visible")
        check(b"OUTSIDE_DIR_CHILD_SECRET.txt" not in plain and
              b"OUTSIDE_DIR_CONTENT_SECRET" not in plain,
              "directory symlink never shows target directory contents")

        session.output = b""
        session.send("\x1b")
        session.drain(0.2)
        session.output = b""
        session.send("/link-missing\r")
        check(session.read_until(missing_target),
              "dangling symlink shows its destination path")
        plain = repaint_screen(session)
        check(missing_target.encode() in plain,
              "dangling symlink destination remains visible")
        check(b"could not read" not in plain,
              "dangling symlink is not an error")

        session.output = b""
        session.send("\x1b")
        session.drain(0.2)
        session.output = b""
        session.send("/link-control\r")
        check(session.read_until("control-?[31m-?-TAIL"),
              "symlink destination text is sanitized")
        plain = repaint_screen(session)
        check(b"control-?[31m-?-TAIL" in plain,
              "control characters in symlink destination are sanitized")

        session.output = b""
        session.send("\x1b")
        session.drain(0.2)
        session.output = b""
        session.send("/regular.txt\r")
        check(session.read_until("REGULAR_UNTRACKED_TEXT"),
              "regular untracked preview still shows bounded text")
        session.output = b""
        session.send("\x1b")
        session.drain(0.2)
        session.output = b""
        session.send("/binary.bin\r")
        check(session.read_until("Binary files /dev/null and b/binary.bin differ"),
              "regular untracked binary preview keeps binary metadata")
        plain = repaint_screen(session)
        check(b"BINARY_SECRET" not in plain,
              "binary untracked preview never shows raw content")
        check(session.quit() == 0, "symlink preview session exits cleanly")
    finally:
        session.close()
    check(repo_snapshot(repo) == before,
          "symlink preview session is read-only")


def config_env(root, name):
    base = os.path.join(root, "config-" + name)
    home = os.path.join(base, "home")
    xdg = os.path.join(base, "xdg")
    os.makedirs(home, exist_ok=True)
    os.makedirs(xdg, exist_ok=True)
    return home, xdg


def write_config(xdg, text):
    path = os.path.join(xdg, "prettygit", "config")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="") as handle:
        handle.write(text)
    return path


def test_config_smoke(root):
    repo = make_repo(os.path.join(root, "config-smoke-repo"))
    newest_date = local_date(1700000000 + 18900)
    home, xdg = config_env(root, "smoke")
    malformed = "[log]\ngroup_by_day = maybe\nunknown_key = true\n"
    write_config(xdg, malformed)
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg}

    result = plain_run(["--help"], repo, env_extra=env)
    check(result.returncode == 0 and result.stderr == b"",
          "help stays clean with malformed config")
    result = plain_run(["--version"], repo, env_extra=env)
    check(result.returncode == 0 and result.stderr == b"",
          "version stays clean with malformed config")

    session = PtySession([], repo, cols=200, lines=24, env_extra=env)
    try:
        check(session.read_until("config: line 2", plain=True),
              "malformed config is reported in the footer notice")
        check(session.read_until("unknown key", plain=True),
              "config warning includes subsequent malformed lines")
        check(session.read_until(newest_date),
              "malformed config keeps default day grouping")
        rc = session.quit()
        check(rc == 0, "malformed config session exits cleanly")
    finally:
        session.close()

    write_config(xdg, "[log]\ngroup_by_day = false\n")
    session = PtySession([], repo, env_extra=env)
    try:
        check(session.read_until("add src/code.txt"), "config log loads")
        session.drain(0.6)
        check(DATE_RE.search(session.output) is None,
              "config group_by_day=false starts without date headers")
        session.send("q")
        check(session.wait_exit() == 0, "group_by_day config exits cleanly")
    finally:
        session.close()

    session = PtySession(["log", "--group-by-day"], repo, env_extra=env)
    try:
        check(session.read_until(newest_date),
              "CLI --group-by-day overrides config group_by_day=false")
        session.send("q")
        check(session.wait_exit() == 0, "override session exits cleanly")
    finally:
        session.close()

    explicit = os.path.join(root, "config-smoke-explicit.ini")
    with open(explicit, "w", encoding="utf-8", newline="") as handle:
        handle.write("[log]\ngraph = false\ngroup_by_day = false\n")
    write_config(xdg, "[log]\ngraph = true\n")
    session = PtySession(["log", "--config", explicit], repo, env_extra=env)
    try:
        check(session.read_until("add src/code.txt"),
              "smoke explicit config log loads")
        session.drain(0.5)
        check(DATE_RE.search(session.output) is None,
              "smoke explicit config hides day headers")
        rc = session.quit()
        check(rc == 0, "smoke explicit config session exits cleanly")
    finally:
        session.close()

    missing_explicit = os.path.join(root, "config-smoke-missing.ini")
    result = plain_run(["log", "--config", missing_explicit], repo,
                       env_extra=env)
    check(result.returncode != 0 and
          missing_explicit.encode() in result.stderr,
          "smoke missing explicit config fails immediately")


def test_config(root):
    repo = make_repo(os.path.join(root, "config-repo"))
    newest_date = local_date(1700000000 + 18900)

    # Config defaults and complementary CLI overrides.
    home, xdg = config_env(root, "defaults")
    write_config(xdg, "[log]\ngraph = true\ngroup_by_day = false\n")
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession([], repo, env_extra=env)
    try:
        check(session.read_until("merge feature branch"), "config graph log loads")
        session.drain(0.6)
        check(b"*" in session.output or "\u25cf".encode() in session.output,
              "config graph=true shows graph indicators")
        check(DATE_RE.search(session.output) is None,
              "config group_by_day=false hides day headers")
        rc = session.quit()
        check(rc == 0, "config defaults session exits cleanly")
    finally:
        session.close()

    session = PtySession(["log", "--group-by-day", "--no-graph"], repo,
                         env_extra=env)
    try:
        check(session.read_until(newest_date),
              "CLI --group-by-day overrides config false")
        session.drain(0.5)
        check(b"*" not in session.output and
              "\u25cf".encode() not in session.output,
              "CLI --no-graph overrides config graph=true")
        rc = session.quit()
        check(rc == 0, "config CLI override session exits cleanly")
    finally:
        session.close()

    # XDG_CONFIG_HOME set, unset, empty and relative; HOME fallback.
    home, xdg = config_env(root, "xdg")
    write_config(xdg, "[log]\ngraph = true\n")
    write_config(os.path.join(home, ".config"), "[log]\ngroup_by_day = false\n")
    absolute_env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession([], repo, env_extra=absolute_env)
    try:
        check(session.read_until("merge feature branch"),
              "absolute XDG config session loads")
        session.drain(0.6)
        check(b"*" in session.output or "\u25cf".encode() in session.output,
              "absolute XDG_CONFIG_HOME config is used")
        check(newest_date.encode() in session.output,
              "HOME fallback config is ignored when XDG is valid")
        rc = session.quit()
        check(rc == 0, "absolute XDG session exits cleanly")
    finally:
        session.close()

    for label, xdg_value in [
        ("empty", ""),
        ("relative", "relative/xdg"),
        ("unset", None),
    ]:
        fallback_env = {"HOME": home, "XDG_CONFIG_HOME": xdg_value}
        session = PtySession([], repo, env_extra=fallback_env)
        try:
            check(session.read_until("merge feature branch"),
                  "XDG %s fallback session loads" % label)
            session.drain(0.6)
            check(DATE_RE.search(session.output) is None,
                  "XDG %s falls back to HOME/.config" % label)
            check(b"*" not in session.output and
                  "\u25cf".encode() not in session.output,
                  "XDG %s ignores XDG config" % label)
            rc = session.quit()
            check(rc == 0, "XDG %s session exits cleanly" % label)
        finally:
            session.close()

    # Malformed file: warning notice, defaults intact, app still starts.
    home, xdg = config_env(root, "malformed")
    write_config(xdg, "[log]\ngroup_by_day = maybe\nunknown_key = true\n")
    malformed_env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession([], repo, cols=200, lines=24,
                         env_extra=malformed_env)
    try:
        check(session.read_until("config: line 2", plain=True),
              "malformed config warning names the line")
        check(session.read_until("invalid value", plain=True),
              "malformed bool warning is visible")
        check(session.read_until("unknown key", plain=True),
              "unknown key warning is visible")
        check(session.read_until(newest_date),
              "malformed config keeps default day headers")
        rc = session.quit()
        check(rc == 0, "malformed config still starts and exits cleanly")
    finally:
        session.close()

    # Missing file: normal start, no config warning.
    home, xdg = config_env(root, "missing")
    missing_env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession([], repo, env_extra=missing_env)
    try:
        check(session.read_until(newest_date),
              "missing config uses defaults with day headers")
        session.drain(0.4)
        check(b"config:" not in session.output,
              "missing config produces no warning")
        rc = session.quit()
        check(rc == 0, "missing config session exits cleanly")
    finally:
        session.close()

    # Editing mid-session is ignored (read once at startup).
    home, xdg = config_env(root, "edit")
    write_config(xdg, "[log]\ngroup_by_day = false\n")
    edit_env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession([], repo, env_extra=edit_env)
    try:
        check(session.read_until("add src/code.txt"), "edit session loads")
        session.drain(0.5)
        check(DATE_RE.search(session.output) is None,
              "edit session starts with config false")
        write_config(xdg, "[log]\ngroup_by_day = true\ngraph = true\n")
        session.output = b""
        session.send("r")
        check(session.read_until("Refreshed"), "edit session refreshes")
        session.drain(0.5)
        check(DATE_RE.search(session.output) is None and
              b"*" not in session.output and
              "\u25cf".encode() not in session.output,
              "mid-session config edits are ignored after r")
        rc = session.quit()
        check(rc == 0, "edit session exits cleanly")
    finally:
        session.close()

    # Help/version and subcommand help stay clean with malformed config.
    home, xdg = config_env(root, "help")
    write_config(xdg, "[log]\ngroup_by_day = nope\n")
    help_env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    result = plain_run(["--help"], repo, env_extra=help_env)
    check(result.returncode == 0 and result.stderr == b"" and
          b"--no-graph" in result.stdout and
          b"group_by_day" in result.stdout,
          "--help documents config and new flags without config warnings")
    result = plain_run(["--version"], repo, env_extra=help_env)
    check(result.returncode == 0 and result.stderr == b"" and
          ("prettygit %s\n" % VERSION).encode() == result.stdout,
          "--version is unaffected by malformed config")
    for args in (["log", "--help"], ["diff", "--help"],
                 ["status", "--help"], ["show", "--help"]):
        result = plain_run(args, repo, env_extra=help_env)
        check(result.returncode == 0 and result.stderr == b"" and
              b"config: line" not in result.stdout,
              "%s stays clean with malformed config" % " ".join(args))
    result = plain_run(["log", "--bogus"], repo, env_extra=help_env)
    check(result.returncode == 2 and b"unsupported option" in result.stderr
          and b"config:" not in result.stderr,
          "pre-TUI option errors do not print config warnings")

    # No config file or .gitconfig is created or modified.
    home, xdg = config_env(root, "nowrite")
    cfg = write_config(xdg, "[log]\ngraph = true\n")
    before_bytes = open(cfg, "rb").read()
    before_mtime = os.stat(cfg).st_mtime_ns
    before_listing = sorted(os.listdir(os.path.dirname(cfg)))
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession([], repo, env_extra=env)
    try:
        check(session.read_until("merge feature branch"),
              "no-write session loads")
        rc = session.quit()
        check(rc == 0, "no-write session exits cleanly")
    finally:
        session.close()
    check(open(cfg, "rb").read() == before_bytes and
          os.stat(cfg).st_mtime_ns == before_mtime and
          sorted(os.listdir(os.path.dirname(cfg))) == before_listing,
          "config file content, mtime and directory are unchanged")
    check(not os.path.exists(os.path.join(home, ".gitconfig")),
          "no .gitconfig is created")

    home, xdg = config_env(root, "nowrite-existing")
    gitconfig = os.path.join(home, ".gitconfig")
    with open(gitconfig, "w", encoding="utf-8") as handle:
        handle.write("[user]\n\tname = Existing\n")
    gitconfig_bytes = open(gitconfig, "rb").read()
    gitconfig_mtime = os.stat(gitconfig).st_mtime_ns
    write_config(xdg, "[general]\nwatch = false\n")
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession(["status"], repo, env_extra=env)
    try:
        check(session.read_until("Branch main"), "existing-gitconfig status loads")
        rc = session.quit()
        check(rc == 0, "existing-gitconfig session exits cleanly")
    finally:
        session.close()
    check(open(gitconfig, "rb").read() == gitconfig_bytes and
          os.stat(gitconfig).st_mtime_ns == gitconfig_mtime,
          "pre-existing .gitconfig is not modified")

    # Diff untracked=false from config; CLI --untracked overrides it.
    diff_repo = make_diff_repo(os.path.join(root, "config-diff-repo"))
    home, xdg = config_env(root, "diff")
    write_config(xdg, "[diff]\nuntracked = false\n")
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession(["diff"], diff_repo, env_extra=env)
    try:
        check(session.read_until("Files (7)"),
              "config untracked=false excludes untracked diff files")
        session.drain(0.4)
        check(b"untracked.txt" not in session.output,
              "config untracked=false hides untracked.txt")
        rc = session.quit()
        check(rc == 0, "diff config session exits cleanly")
    finally:
        session.close()

    session = PtySession(["diff", "--untracked"], diff_repo, env_extra=env)
    try:
        check(session.read_until("Files (8)"),
              "CLI --untracked overrides config untracked=false")
        session.drain(0.4)
        check(b"untracked.txt" in session.output,
              "CLI --untracked lists untracked.txt")
        rc = session.quit()
        check(rc == 0, "diff override session exits cleanly")
    finally:
        session.close()

    # [general] watch=true enables live refresh; --no-watch overrides it;
    # show ignores it.
    watch_repo = make_watch_log_repo(os.path.join(root, "config-watch-repo"))
    home, xdg = config_env(root, "watch")
    write_config(xdg, "[general]\nwatch = true\n")
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    session = PtySession(["log"], watch_repo, env_extra=env)
    try:
        check(session.read_until("Live refresh enabled", timeout=6),
              "config watch=true enables live refresh")
        check(session.read_until("watch tip commit"),
              "config watch view loads")
        rc = session.quit()
        check(rc == 0, "config watch session exits cleanly")
    finally:
        session.close()

    session = PtySession(["log", "--no-watch"], watch_repo, env_extra=env)
    try:
        check(session.read_until("watch tip commit"),
              "--no-watch overrides config watch=true")
        session.drain(0.4)
        check(b"Live refresh enabled" not in session.output and
              session.proc.poll() is None,
              "--no-watch starts without live refresh")
        rc = session.quit()
        check(rc == 0, "--no-watch session exits cleanly")
    finally:
        session.close()

    session = PtySession(["show", "HEAD"], repo, cols=100, lines=24,
                         env_extra=env)
    try:
        check(session.read_until("add src/code.txt"),
              "show starts with config watch=true")
        session.drain(0.4)
        check(b"Live refresh" not in session.output,
              "show ignores config watch")
        rc = session.quit()
        check(rc == 0, "show config watch session exits cleanly")
    finally:
        session.close()


def test_config_watch_notice(root):
    repo = make_repo(os.path.join(root, "config-watch-notice-repo"))
    home, xdg = config_env(root, "watch-notice")
    write_config(xdg, "[general]\nwatch = true\n[log]\ngraph = maybe\n")
    env = {
        "HOME": home,
        "XDG_CONFIG_HOME": xdg,
        "PRETTYGIT_TEST_WATCH_UNAVAILABLE": "1",
    }
    session = PtySession(["log"], repo, cols=220, lines=24, env_extra=env)
    try:
        check(session.read_until("Live refresh unavailable", plain=True),
              "unavailable watch warning is shown")
        check(session.read_until("press r to refresh", plain=True),
              "unavailable watch warning keeps manual refresh hint")
        check(session.read_until("config: line 4", plain=True),
              "config warning is preserved beside the watch warning")
        check(session.read_until("invalid value for [log] graph", plain=True),
              "combined notice keeps the config warning detail")
        check(session.proc.poll() is None,
              "combined watch/config notice keeps the UI interactive")
        rc = session.quit()
        check(rc == 0, "combined watch/config notice session exits cleanly")
    finally:
        session.close()


def test_config_explicit(root):
    repo = make_repo(os.path.join(root, "config-explicit-repo"))
    newest_date = local_date(1700000000 + 18900)
    home, xdg = config_env(root, "explicit")
    # The default XDG config conflicts with the explicit file; the explicit
    # file replaces it entirely rather than merging.
    write_config(xdg, "[log]\ngraph = true\n")
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg}
    explicit = os.path.join(root, "config-explicit.ini")
    os.makedirs(os.path.dirname(explicit), exist_ok=True)

    def write_explicit(text):
        with open(explicit, "w", encoding="utf-8", newline="") as handle:
            handle.write(text)
        return explicit

    write_explicit("[log]\ngraph = false\ngroup_by_day = false\n")
    session = PtySession(["log", "--config", explicit], repo, env_extra=env)
    try:
        check(session.read_until("add src/code.txt"),
              "explicit config log loads")
        session.drain(0.6)
        check(DATE_RE.search(session.output) is None,
              "explicit config group_by_day=false hides day headers")
        check(b"*" not in session.output and
              "\u25cf".encode() not in session.output,
              "explicit config replaces XDG config (graph=false wins)")
        rc = session.quit()
        check(rc == 0, "explicit config session exits cleanly")
    finally:
        session.close()

    session = PtySession(["log", "--config=" + explicit], repo,
                         env_extra=env)
    try:
        check(session.read_until("add src/code.txt"),
              "--config=FILE log loads")
        session.drain(0.5)
        check(DATE_RE.search(session.output) is None,
              "--config=FILE applies the explicit config")
        rc = session.quit()
        check(rc == 0, "--config=FILE session exits cleanly")
    finally:
        session.close()

    session = PtySession(["log", "--config", explicit, "--group-by-day"],
                         repo, env_extra=env)
    try:
        check(session.read_until(newest_date),
              "CLI --group-by-day overrides explicit config false")
        rc = session.quit()
        check(rc == 0, "explicit config CLI override exits cleanly")
    finally:
        session.close()

    missing = os.path.join(root, "config-explicit-missing.ini")
    result = plain_run(["log", "--config", missing], repo, env_extra=env)
    check(result.returncode != 0 and result.stdout == b"" and
          missing.encode() in result.stderr and
          b"prettygit:" in result.stderr,
          "missing explicit config exits nonzero with path on stderr")
    for args in (["status", "--config", missing],
                 ["diff", "--config", missing],
                 ["show", "HEAD", "--config", missing]):
        result = plain_run(args, repo, env_extra=env)
        check(result.returncode != 0 and result.stdout == b"" and
              missing.encode() in result.stderr,
              "%s rejects missing explicit config before the TUI" % args[0])

    result = plain_run(["log", "--config"], repo, env_extra=env)
    check(result.returncode == 2 and b"--config" in result.stderr and
          result.stdout == b"",
          "--config without value is a parse error")
    result = plain_run(["log", "--config="], repo, env_extra=env)
    check(result.returncode == 2 and b"--config" in result.stderr and
          result.stdout == b"",
          "--config= empty is a parse error")

    for args in (["log", "--config", missing, "--help"],
                 ["diff", "--config", missing, "--help"],
                 ["status", "--config", missing, "--help"],
                 ["show", "--config", missing, "--help"]):
        result = plain_run(args, repo, env_extra=env)
        check(result.returncode == 0 and result.stderr == b"" and
              b"Usage:" in result.stdout and
              b"cannot read config file" not in result.stderr,
              "%s help wins over missing explicit config" % " ".join(args))

    result = plain_run(["log", "--config", missing, "--bogus"], repo,
                       env_extra=env)
    check(result.returncode == 2 and
          b"unsupported option" in result.stderr and
          b"cannot read config file" not in result.stderr,
          "unknown option wins over missing explicit config")

    write_explicit("[log]\ngroup_by_day = maybe\n")
    session = PtySession(["log", "--config", explicit], repo,
                         cols=200, lines=24, env_extra=env)
    try:
        check(session.read_until("config: line 2", plain=True),
              "malformed explicit config is reported in-app")
        check(session.read_until(newest_date),
              "malformed explicit config keeps default grouping")
        check(session.proc.poll() is None,
              "malformed explicit config still starts the UI")
        rc = session.quit()
        check(rc == 0, "malformed explicit config session exits cleanly")
    finally:
        session.close()

    write_explicit("[general]\nwatch = false\n")
    session = PtySession(["status", "--config", explicit], repo,
                         env_extra=env)
    try:
        check(session.read_until("Branch main"),
              "status --config FILE starts")
        rc = session.quit()
        check(rc == 0, "status --config session exits cleanly")
    finally:
        session.close()

    diff_repo = make_diff_repo(os.path.join(root, "config-explicit-diff-repo"))
    write_explicit("[diff]\nuntracked = false\n")
    session = PtySession(["diff", "--config", explicit], diff_repo,
                         env_extra=env)
    try:
        check(session.read_until("Files (7)"),
              "diff --config FILE applies explicit config")
        session.drain(0.4)
        check(b"untracked.txt" not in session.output,
              "diff explicit untracked=false hides untracked files")
        rc = session.quit()
        check(rc == 0, "diff --config session exits cleanly")
    finally:
        session.close()

    write_explicit("[general]\nwatch = true\n")
    session = PtySession(["show", "HEAD", "--config", explicit], repo,
                         cols=100, lines=24, env_extra=env)
    try:
        check(session.read_until("add src/code.txt"),
              "show HEAD --config FILE starts with config not a revision")
        session.drain(0.4)
        check(b"Live refresh" not in session.output,
              "show --config still ignores watch from config")
        rc = session.quit()
        check(rc == 0, "show --config session exits cleanly")
    finally:
        session.close()

    # status/show parse errors for missing or empty --config values.
    for args in (["status", "--config"], ["status", "--config="],
                 ["show", "--config"], ["show", "--config="]):
        result = plain_run(args, repo, env_extra=env)
        check(result.returncode == 2 and result.stdout == b"" and
              b"--config" in result.stderr and
              b"non-empty file path" in result.stderr,
              "%s is a parse error with no TUI" % " ".join(args))

    # Repeated --config is last-wins; the earlier missing path is never read.
    write_explicit("[general]\nwatch = false\n")
    session = PtySession(
        ["status", "--config", missing, "--config", explicit], repo,
        env_extra=env)
    try:
        check(session.read_until("Branch main"),
              "status last --config wins over earlier missing path")
        rc = session.quit()
        check(rc == 0, "status last-wins config session exits cleanly")
    finally:
        session.close()

    session = PtySession(
        ["show", "HEAD", "--config", missing, "--config", explicit], repo,
        cols=100, lines=24, env_extra=env)
    try:
        check(session.read_until("add src/code.txt"),
              "show last --config wins over earlier missing path")
        rc = session.quit()
        check(rc == 0, "show last-wins config session exits cleanly")
    finally:
        session.close()

    # show --config FILE without a revision defaults to HEAD (the CLI has
    # no "revision required" error; without a tty it fails before the UI).
    result = plain_run(["show", "--config", explicit], repo, env_extra=env)
    check(result.returncode != 0 and result.stdout == b"" and
          b"requires an interactive terminal" in result.stderr,
          "show --config without revision fails cleanly without a tty")
    session = PtySession(["show", "--config", explicit], repo,
                         cols=100, lines=24, env_extra=env)
    try:
        check(session.read_until("add src/code.txt"),
              "show --config without revision opens HEAD inspector")
        rc = session.quit()
        check(rc == 0, "show default-HEAD config session exits cleanly")
    finally:
        session.close()

    # Shorthand invocation with a leading --config option.
    write_explicit("[log]\ngraph = true\ngroup_by_day = false\n")
    session = PtySession(["--config", explicit], repo, env_extra=env)
    try:
        check(session.read_until("add src/code.txt"),
              "shorthand --config log loads")
        session.drain(0.6)
        check(b"*" in session.output or "\u25cf".encode() in session.output,
              "shorthand --config applies graph=true")
        check(DATE_RE.search(session.output) is None,
              "shorthand --config applies group_by_day=false")
        rc = session.quit()
        check(rc == 0, "shorthand --config session exits cleanly")
    finally:
        session.close()


THEME_ANCHORS = {
    "system": (b"]4;16;rgb:dc/f0/e1", b"]4;24;rgb:d6/dd/f5"),
    "catppuccin-latte": (b"]4;16;rgb:da/e7/dc", b"]4;24;rgb:cc/d0/da"),
    "catppuccin-mocha": (b"]4;16;rgb:2e/35/3b", b"]4;24;rgb:30/31/44"),
    "solarized-light": (b"]4;16;rgb:ee/ea/c7", b"]4;24;rgb:ed/e8/d4"),
    "solarized-dark": (b"]4;16;rgb:10/38/2f", b"]4;24;rgb:06/36/42"),
    "gruvbox-light": (b"]4;16;rgb:eb/e1/b0", b"]4;24;rgb:d4/c4/a0"),
    "gruvbox-dark": (b"]4;16;rgb:39/39/27", b"]4;24;rgb:50/48/45"),
}

THEME_NAMES = [
    "system",
    "catppuccin-latte",
    "catppuccin-mocha",
    "solarized-light",
    "solarized-dark",
    "gruvbox-light",
    "gruvbox-dark",
]


def wait_theme_anchor(session, anchor, timeout=6.0):
    """Wait until a lowercase OSC 4 anchor appears in session output."""
    needle = anchor.lower()
    deadline = time.time() + timeout
    while time.time() < deadline:
        if needle in session.output.lower():
            return True
        session.drain(0.1)
    return needle in session.output.lower()


def theme_search_marked(output, word, current):
    attrs = rb"(?:0;)?(?:1;4|4;1)" if current else rb"(?:0;)?4"
    return re.search(rb"\x1b\[" + attrs + rb"m(?:\x1b\[[0-9;]*m)*" +
                     re.escape(word), output) is not None


def theme_smoke(root, repo):
    for theme in THEME_NAMES:
        env = {"COLORFGBG": "0;15"} if theme == "system" else {}
        session = PtySession(["log", "--theme", theme], repo, cols=110,
                             lines=24, env_extra=env)
        try:
            check(session.read_until("feature change"),
                  "theme smoke log loads: %s" % theme)
            session.output = b""
            session.send("3")
            check(session.read_until("Files ("),
                  "theme smoke diff loads: %s" % theme)
            check(session.quit() == 0,
                  "theme smoke exits cleanly: %s" % theme)
        finally:
            session.close()


def test_themes_smoke(root):
    repo = make_diff_repo(os.path.join(root, "themes-smoke-repo"))
    theme_smoke(root, repo)


def test_themes(root):
    repo = make_diff_repo(os.path.join(root, "themes-repo"))
    before = repo_snapshot(repo)

    # Each theme renders log, status, diff (unified + side-by-side) and the
    # inspector, survives a resize, and underlines search matches.
    for theme in THEME_NAMES:
        env = {"COLORFGBG": "0;15"} if theme == "system" else {}
        add_anchor, sel_anchor = THEME_ANCHORS[theme]
        session = PtySession(["log", "--theme", theme], repo,
                             cols=120, lines=30, env_extra=env)
        try:
            check(session.read_until("feature change"),
                  "theme log loads: %s" % theme)
            check(wait_theme_anchor(session, add_anchor) and
                  wait_theme_anchor(session, sel_anchor),
                  "theme emits ADD_BG/SELECT_BG anchors: %s" % theme)

            session.output = b""
            session.send("/feature\r")
            check(session.read_until("match(es)") and
                  theme_search_marked(session.output, b"feature", True),
                  "theme log search underlines match: %s" % theme)
            session.send("\x1b")
            session.drain(0.2)

            session.output = b""
            session.send("\r")
            check(session.read_until("Files ("),
                  "theme inspector opens: %s" % theme)
            session.send("\x1b")
            check(session.read_until("feature change"),
                  "theme inspector closes back to log: %s" % theme)

            session.output = b""
            session.send("2")
            check(session.read_until("Branch main"),
                  "theme status loads: %s" % theme)

            session.output = b""
            session.send("3")
            check(session.read_until("Files ("),
                  "theme diff loads: %s" % theme)
            session.output = b""
            session.send("/code.ts\r")
            check(session.read_until("changed", timeout=10),
                  "theme diff patch loads: %s" % theme)
            session.send("\x1b")
            session.drain(0.2)
            session.output = b""
            session.send("s")
            check(session.read_until("changed", timeout=10),
                  "theme side-by-side repaints: %s" % theme)
            session.output = b""
            session.resize(150, 32)
            check(session.read_until("changed", timeout=10),
                  "theme survives mid-session resize: %s" % theme)
            check(session.quit() == 0,
                  "theme session exits cleanly: %s" % theme)
        finally:
            session.close()

    # --theme is accepted by status, diff and show as well.
    for args, ready, theme in [
            (["status", "--theme", "gruvbox-dark"], "Branch main",
             "gruvbox-dark"),
            (["diff", "--theme=catppuccin-latte"], "Files (",
             "catppuccin-latte"),
            (["show", "HEAD", "--theme", "solarized-light"], "Files (",
             "solarized-light")]:
        session = PtySession(args, repo, cols=120, lines=24)
        try:
            check(session.read_until(ready),
                  "--theme accepted by %s" % args[0])
            check(wait_theme_anchor(session, THEME_ANCHORS[theme][0]),
                  "--theme palette applied by %s" % args[0])
            check(session.quit() == 0,
                  "%s --theme exits cleanly" % args[0])
        finally:
            session.close()

    # Invalid/missing CLI values fail before the TUI with exit 2.
    for args in (
            ["log", "--theme"],
            ["log", "--theme="],
            ["log", "--theme", "Catppuccin"],
            ["status", "--theme", "system-light"],
            ["diff", "--theme"],
            ["diff", "--theme="],
            ["diff", "--theme", "nope"],
            ["show", "--theme="],
            ["show", "HEAD", "--theme", "bogus"]):
        result = plain_run(args, repo)
        check(result.returncode == 2 and b"--theme" in result.stderr and
              result.stdout == b"",
              "bad --theme fails before TUI: %s" % " ".join(args))

    # Family follows a live OSC 11 background change to the other side.
    session = PtySession(["log", "--theme", "catppuccin"], repo,
                         cols=120, lines=30, env_extra={"COLORFGBG": "0;15"})
    try:
        check(session.read_until("feature change"),
              "family theme log loads")
        check(wait_theme_anchor(session, THEME_ANCHORS["catppuccin-latte"][0]),
              "family starts on the light side")
        session.output = b""
        session.send(b"\x1b]11;rgb:12/14/20\x07")
        check(wait_theme_anchor(session,
                                THEME_ANCHORS["catppuccin-mocha"][0]) and
              wait_theme_anchor(session,
                                THEME_ANCHORS["catppuccin-mocha"][1]),
              "family switches live to the dark side")
        check(session.quit() == 0, "family live switch exits cleanly")
    finally:
        session.close()

    # Pinned variant ignores OSC 11 background replies (no palette emit).
    session = PtySession(["log", "--theme", "catppuccin-mocha"], repo,
                         cols=120, lines=30, env_extra={"COLORFGBG": "0;15"})
    try:
        check(session.read_until("feature change"),
              "pinned theme log loads")
        check(wait_theme_anchor(session, THEME_ANCHORS["catppuccin-mocha"][0]),
              "pinned starts with its palette")
        session.output = b""
        session.send(b"\x1b]11;rgb:ffff/fafa/f0f0\x07")
        session.drain(0.5)
        check(b"]4;" not in session.output,
              "pinned ignores a live light reply")
        session.output = b""
        session.send("r")
        check(session.read_until(b"\x1b]11;?", timeout=4),
              "pinned refresh still rechecks background")
        session.output = b""
        session.send(b"\x1b]11;rgb:ffff/fafa/f0f0\x07")
        session.drain(0.5)
        check(b"]4;" not in session.output,
              "pinned ignores the refreshed light reply")
        check(session.quit() == 0, "pinned session exits cleanly")
    finally:
        session.close()

    # Mixed [general] theme_light/theme_dark families, with CLI override.
    home, xdg = config_env(root, "themes-mixed")
    write_config(xdg, "[general]\n"
                      "theme_light = gruvbox-light\n"
                      "theme_dark = solarized-dark\n")
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg, "COLORFGBG": "0;15"}
    session = PtySession(["log"], repo, cols=120, lines=30, env_extra=env)
    try:
        check(session.read_until("feature change"),
              "mixed theme_light/theme_dark config log loads")
        check(wait_theme_anchor(session, THEME_ANCHORS["gruvbox-light"][0]),
              "config light side uses gruvbox-light")
        check(b"]4;16;rgb:10/38/2f" not in session.output.lower(),
              "config light side does not apply dark variant")
        session.output = b""
        session.send(b"\x1b]11;rgb:12/14/20\x07")
        check(wait_theme_anchor(session, THEME_ANCHORS["solarized-dark"][0]),
              "config dark side follows background to solarized-dark")
        check(session.quit() == 0, "mixed config session exits cleanly")
    finally:
        session.close()

    session = PtySession(["log", "--theme", "catppuccin-mocha"], repo,
                         cols=120, lines=24, env_extra=env)
    try:
        check(session.read_until("feature change"),
              "CLI theme override log loads")
        check(wait_theme_anchor(session, THEME_ANCHORS["catppuccin-mocha"][0]),
              "CLI variant overrides config theme keys")
        session.drain(0.4)
        lowered = session.output.lower()
        check(THEME_ANCHORS["gruvbox-light"][0] not in lowered and
              THEME_ANCHORS["solarized-dark"][0] not in lowered,
              "CLI override replaces all config theme sides")
        check(session.quit() == 0, "CLI override session exits cleanly")
    finally:
        session.close()

    # Invalid config value warns per key and only that key falls back.
    home, xdg = config_env(root, "themes-invalid")
    write_config(xdg, "[general]\n"
                      "theme_light = gruvbox-dark\n"
                      "theme_dark = solarized-dark\n")
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg, "COLORFGBG": "0;15"}
    session = PtySession(["log"], repo, cols=200, lines=24, env_extra=env)
    try:
        check(session.read_until("config: line 2", plain=True),
              "invalid theme config is reported in-app")
        check(session.read_until("invalid value for [general] theme_light",
                                 plain=True),
              "invalid theme warning names the key")
        check(wait_theme_anchor(session, THEME_ANCHORS["system"][0]),
              "invalid theme_light falls back to system light")
        session.output = b""
        session.send(b"\x1b]11;rgb:12/14/20\x07")
        check(wait_theme_anchor(session, THEME_ANCHORS["solarized-dark"][0]),
              "valid theme_dark still applies after peer key warning")
        check(session.quit() == 0, "invalid theme config exits cleanly")
    finally:
        session.close()

    # Config is read once: edits during the session are ignored after 'r'.
    home, xdg = config_env(root, "themes-edit")
    write_config(xdg, "[general]\ntheme = catppuccin\n")
    env = {"HOME": home, "XDG_CONFIG_HOME": xdg, "COLORFGBG": "0;15"}
    session = PtySession(["log"], repo, cols=120, lines=24, env_extra=env)
    try:
        check(session.read_until("feature change"),
              "config edit session loads")
        check(wait_theme_anchor(session, THEME_ANCHORS["catppuccin-latte"][0]),
              "initial config family selects catppuccin-latte")
        write_config(xdg, "[general]\ntheme = gruvbox\n")
        session.output = b""
        session.send("r")
        check(session.read_until(b"\x1b]11;?", timeout=4),
              "refresh rechecks background without rereading config")
        session.output = b""
        session.send(b"\x1b]11;rgb:12/14/20\x07")
        check(wait_theme_anchor(session,
                                THEME_ANCHORS["catppuccin-mocha"][0]),
              "mid-session config edit is ignored after refresh")
        session.drain(0.3)
        check(THEME_ANCHORS["gruvbox-dark"][0] not in session.output.lower(),
              "edited theme is not applied mid-session")
        check(session.quit() == 0, "config edit session exits cleanly")
    finally:
        session.close()

    # Reduced-color TERM=xterm: log and diff stay usable for every theme.
    for theme in THEME_NAMES:
        env = {"TERM": "xterm"}
        if theme == "system":
            env["COLORFGBG"] = "0;15"
        session = PtySession(["log", "--theme", theme], repo, cols=100,
                             lines=24, env_extra=env)
        try:
            check(session.read_until("feature change"),
                  "reduced-color log loads: %s" % theme)
            session.output = b""
            session.send("3")
            check(session.read_until("Files ("),
                  "reduced-color diff loads: %s" % theme)
            check(session.quit() == 0,
                  "reduced-color session exits cleanly: %s" % theme)
        finally:
            session.close()

    # A 256-color terminfo without palette rewriting forces quantized
    # indices instead of init_color (screen-256color has no ccc).
    have_tier_b = False
    if shutil.which("infocmp"):
        probe = subprocess.run(["infocmp", "screen-256color"],
                               stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
        have_tier_b = probe.returncode == 0
    if have_tier_b:
        session = PtySession(["diff", "--theme", "catppuccin-mocha",
                              "--", "code.ts"], repo, cols=120, lines=30,
                             env_extra={"TERM": "screen-256color"})
        try:
            check(session.read_until("changed", timeout=10),
                  "256-color quantized theme diff loads")
            session.drain(0.3)
            check(b"]4;" not in session.output and
                  re.search(rb"48;5;\d+", session.output) is not None,
                  "256-color tier avoids palette rewrite and uses indices")
            check(session.quit() == 0,
                  "256-color quantized theme exits cleanly")
        finally:
            session.close()

    check(repo_snapshot(repo) == before,
          "themes are read-only (repository state unchanged)")


def main():
    if not os.path.exists(BIN):
        print("binary not found: %s" % BIN)
        return 2
    root = tempfile.mkdtemp(prefix="prettygit-integration-")
    repo = os.path.join(root, "repo")
    try:
        make_repo(repo)
        test_plain_cli(repo)
        test_basic_session(repo)
        test_watch_smoke(root)
        test_config_smoke(root)
        test_themes_smoke(root)
        test_empty_repo()
        test_fake_git_failure(repo)
        if not QUICK:
            test_scope(repo)
            test_log_redraw(root)
            test_graph(repo)
            test_footer(repo)
            test_help_clicks(repo)
            test_day_grouping(repo)
            test_config(root)
            test_config_explicit(root)
            test_config_watch_notice(root)
            test_branch_header(root)
            test_status(root)
            test_status_upstream_and_states(root)
            test_diff(root)
            test_log_header_position(repo)
            test_diff_header_hidden_sidebar(root)
            test_subdir_path_base(root)
            test_untracked_symlinks(root)
            test_patch_redraw(root)
            test_long_hunk_viewport(root)
            test_resize_layout(root)
            test_status_to_diff(root)
            test_inspector(root)
            test_continuous_nav(root)
            test_log_theme(repo)
            test_themes(root)
            test_responsive_matrix(root)
            test_terminal_restoration(root)
            test_scrollbars(root)
            test_diff_affordances(root)
            test_inline_changes(root)
            test_diff_gutters(root)
            test_focus_selection(root)
            test_diff_dir_collapse(root)
            test_diff_file_tree(root)
            test_diff_tree_refresh_preserve(root)
            test_diff_tree_refresh_viewport(root)
            test_diff_tree_orderfile(root)
            test_diff_tree_narrow_labels(root)
            test_stale_patch_selection(root)
            test_patch_cancellation(root)
            test_search_highlights(root)
            test_search(repo)
            test_refresh_and_readonly(repo)
            test_resize_and_small(repo)
            test_mouse(repo)
            test_paging(root)
            test_go_end(root)
            test_watch_refresh(root)
            test_watch_pruning(root)
            test_watch_ignored_prefixes(root)
            test_watch_extras(root)
    finally:
        shutil.rmtree(root, ignore_errors=True)

    print("%d checks, %d failures" % (CHECKS, len(FAILURES)))
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
