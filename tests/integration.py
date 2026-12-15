#!/usr/bin/env python3
"""Integration tests for PrettyGit v0.1 (log view).

Runs the built binary in a pseudo-terminal against temporary Git repositories
(never a real one) and checks CLI behaviour, scope handling, search, graph,
refresh, resize, small terminals, empty repositories, subprocess failure and
read-only repository integrity.

Usage: python3 tests/integration.py [path-to-prettygit]
Environment:
  PG_QUICK=1          only the smoke subset (used by `make sanitize`)
  PRETTYGIT_BIN=...   binary path override (otherwise argv[1] or ./prettygit)
"""

import fcntl
import hashlib
import os
import pty
import re
import select
import shutil
import signal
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
    if extra:
        env.update(extra)
    return env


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
    commit(path, "first ✨ unicode subject", t0)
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


def repo_snapshot(repo):
    """State that a read-only viewer must never change."""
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
        hashlib.sha256(open(index, "rb").read()).hexdigest()
        if os.path.exists(index)
        else None
    )
    return snapshot


class PtySession:
    def __init__(self, args, cwd, cols=80, lines=24, env_extra=None):
        self.master, self.slave = pty.openpty()
        self.set_winsize(cols, lines)
        self.original_termios = termios.tcgetattr(self.slave)
        env = base_env(env_extra)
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

    def read_until(self, needle, timeout=6.0):
        if isinstance(needle, str):
            needle = needle.encode("utf-8")
        deadline = time.time() + timeout
        while time.time() < deadline:
            if needle in self.output:
                return True
            if self.proc.poll() is not None:
                self.drain(0.3)
                return needle in self.output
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
        return needle in self.output

    def drain(self, seconds=0.45):
        deadline = time.time() + seconds
        start = len(self.output)
        while time.time() < deadline:
            r, _, _ = select.select([self.master], [], [], 0.1)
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

    result = plain_run(["log", "--help"], repo)
    check(result.returncode == 0, "log --help exits 0")

    result = plain_run(["--version"], repo)
    check(result.returncode == 0 and b"prettygit 0.1.0" in result.stdout,
          "--version prints the version")

    result = plain_run(["log", "--pretty=raw"], repo)
    check(result.returncode != 0, "unsupported option fails nonzero")
    check(b"unsupported option" in result.stderr,
          "unsupported option is reported explicitly")

    result = plain_run(["log", "-n", "abc"], repo)
    check(result.returncode != 0, "invalid -n value fails nonzero")

    result = plain_run(["status"], repo)
    check(result.returncode != 0 and b"not available" in result.stderr,
          "status is explicitly unavailable in v0.1")

    result = plain_run(["diff"], repo)
    check(result.returncode != 0, "diff is explicitly unavailable in v0.1")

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
    session = PtySession([], repo)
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
        initial = session.output
        session.send("j")
        session.drain()
        check(len(session.output) > len(initial),
              "j redraws with the next commit selected")
        session.send("k")
        session.drain()
        session.send("?")
        check(session.read_until("Search (loaded commits only)"),
              "? opens help")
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


def test_graph(repo):
    session = PtySession(["log", "--graph"], repo)
    try:
        check(session.read_until("merge feature branch"),
              "graph mode shows history")
        session.drain(0.6)
        check(b"*" in session.output, "graph mode draws commit markers")
        check(b"|" in session.output or b"\\" in session.output,
              "graph mode preserves connector lines")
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
        check(b"*" in session.output, "g toggles the graph on")
        session.quit()
    finally:
        session.close()


DATE_RE = re.compile(rb"\d{4}-\d{2}-\d{2}")


def local_date(ts):
    return time.strftime("%Y-%m-%d", time.localtime(ts))


def test_day_grouping(repo):
    # Fixture timestamps are author == committer; newest HEAD commit is
    # "add src/code.txt" at 1700000000 + 18900.
    newest_date = local_date(1700000000 + 18900)

    # Default: no date headers.
    session = PtySession([], repo)
    try:
        check(session.read_until("merge feature branch"),
              "grouping view loads")
        session.drain(0.6)
        check(DATE_RE.search(session.output) is None,
              "day grouping is off by default")
        session.output = b""
        session.send("d")
        check(session.read_until(newest_date),
              "d toggles day grouping on (local-date header)")
        session.output = b""
        session.send("d")
        chunk = session.drain(0.7)
        check(DATE_RE.search(chunk) is None,
              "d toggles day grouping off again")
        check(session.proc.poll() is None,
              "selection/navigation survive grouping toggles")
        session.send("j")
        session.drain()
        rc = session.quit()
        check(rc == 0, "grouping session exits cleanly")
    finally:
        session.close()

    # CLI flag, and combined with graph mode.
    for args in (["log", "--group-by-day", "HEAD"],
                 ["log", "--group-by-day", "--graph", "HEAD"]):
        session = PtySession(args, repo)
        try:
            check(session.read_until(newest_date),
                  "--group-by-day shows headers (%s)" % args)
            if "--graph" in args:
                session.drain(0.5)
                check(b"*" in session.output,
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
    session = PtySession(["log", "--group-by-day", "HEAD"], repo)
    try:
        check(session.read_until(local_date(committer_ts)),
              "header uses committer local date")
        session.drain(0.6)
        check(local_date(author_ts).encode() not in session.output,
              "header does not use author local date")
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
        rc = session.quit()
        check(rc == 0, "refresh session exits cleanly")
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


def test_paging(root):
    repo = make_large_repo(os.path.join(root, "large-repo"))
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
        test_empty_repo()
        test_fake_git_failure(repo)
        if not QUICK:
            test_scope(repo)
            test_graph(repo)
            test_day_grouping(repo)
            test_search(repo)
            test_refresh_and_readonly(repo)
            test_resize_and_small(repo)
            test_mouse(repo)
            test_paging(root)
    finally:
        shutil.rmtree(root, ignore_errors=True)

    print("%d checks, %d failures" % (CHECKS, len(FAILURES)))
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
