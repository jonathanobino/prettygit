#!/usr/bin/env python3
"""Reproducible PrettyGit v0.1 benchmarks.

Builds a synthetic repository (620 commits created with git commit-tree,
plus one pathological 10k-character subject), then measures with the
release binary in a pty:

  * stripped binary size
  * first-frame latency (spawn -> newest commit visible), warm, median
  * viewer RSS while idle on the first page (ps, viewer only)
  * Git subprocess RSS for the equivalent first-page query (/usr/bin/time)
  * idle CPU over 2 s (viewer only, ps process times)
  * key-to-output latency for j and r (pty harness latency, not pure redraw)

Usage: python3 benchmarks/bench.py [path-to-prettygit] [--keep-fixture]
Targets (SPEC section 10, treated as hypotheses): binary < 1 MiB,
log viewer RSS < 10 MiB, first frame < 100 ms, redraw < 16 ms, idle ~0%.
Target misses are reported, not hidden; the script still exits 0. Incomplete
diff measurement series (missing markers/timeouts) print FAIL and exit 1.
"""

import fcntl
import os
import pty
import select
import statistics
import struct
import subprocess
import sys
import tempfile
import termios
import time

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./prettygit")
KEEP = "--keep-fixture" in sys.argv
N_COMMITS = 620
RUNS = 7


def make_fixture(path):
    os.makedirs(path)
    env = dict(os.environ)
    env.update(
        {
            "GIT_AUTHOR_NAME": "Bench Author",
            "GIT_AUTHOR_EMAIL": "bench@example.com",
            "GIT_COMMITTER_NAME": "Bench Author",
            "GIT_COMMITTER_EMAIL": "bench@example.com",
        }
    )

    def git(*args, input_text=None, extra_env=None):
        e = dict(env)
        if extra_env:
            e.update(extra_env)
        return subprocess.run(
            ["git"] + list(args),
            cwd=path,
            env=e,
            input=input_text,
            capture_output=True,
            text=True,
            check=True,
            timeout=60,
        )

    git("init", "-q", "-b", "main", ".")
    tree = git("mktree", input_text="").stdout.strip()
    now = int(time.time())
    parent = None
    first_hash = None
    branch_hash = None
    for i in range(N_COMMITS):
        stamp = "%d +0000" % (now - (N_COMMITS - i) * 3600)
        if i == 0:
            message = "commit-0000 " + "x" * 10000
        else:
            message = "commit-%04d regular subject" % i
        args = ["commit-tree", tree]
        if parent:
            args += ["-p", parent]
        args += ["-m", message]
        parent = git(
            *args,
            extra_env={"GIT_AUTHOR_DATE": stamp, "GIT_COMMITTER_DATE": stamp},
        ).stdout.strip()
        if i == 0:
            first_hash = parent
        if i == 100:
            branch_hash = parent
    git("update-ref", "refs/heads/main", parent)
    git("update-ref", "refs/heads/bench-feature", branch_hash)
    git("tag", "vbench", parent)
    git("symbolic-ref", "HEAD", "refs/heads/main")
    _ = first_hash
    return path


def set_winsize(fd, cols, lines):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", lines, cols, 0, 0))


class PtyRun:
    def __init__(self, cwd, args=(), *, binary=None, cols=80, lines=24,
                 controlling_tty=False):
        self.master, self.slave = pty.openpty()
        set_winsize(self.slave, cols, lines)
        env = dict(os.environ)
        env.update({"TERM": "xterm-256color", "LANG": "en_US.UTF-8"})
        popen_kwargs = {}
        if controlling_tty:
            def attach_tty():
                os.setsid()
                fcntl.ioctl(0, termios.TIOCSCTTY, 0)

            popen_kwargs["preexec_fn"] = attach_tty
        else:
            popen_kwargs["start_new_session"] = True
        self.proc = subprocess.Popen(
            [binary or BIN] + list(args),
            cwd=cwd,
            stdin=self.slave,
            stdout=self.slave,
            stderr=self.slave,
            env=env,
            close_fds=True,
            **popen_kwargs,
        )
        os.close(self.slave)
        self.slave = -1

    def read_until(self, needle, timeout=10.0):
        deadline = time.time() + timeout
        buffer = b""
        while time.time() < deadline:
            r, _, _ = select.select([self.master], [], [], 0.1)
            if r:
                try:
                    data = os.read(self.master, 65536)
                except OSError:
                    break
                if not data:
                    break
                buffer += data
                if needle in buffer:
                    return True, buffer
            if self.proc.poll() is not None:
                break
        return needle in buffer, buffer

    def wait_any_output(self, timeout=10.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            r, _, _ = select.select([self.master], [], [], 0.05)
            if r:
                try:
                    data = os.read(self.master, 65536)
                except OSError:
                    break
                if data:
                    return True
        return False

    def drain(self, seconds=0.3):
        deadline = time.time() + seconds
        while time.time() < deadline:
            r, _, _ = select.select([self.master], [], [], 0.05)
            if r:
                try:
                    if not os.read(self.master, 65536):
                        break
                except OSError:
                    break

    def quit(self):
        if self.proc.poll() is None:
            os.write(self.master, b"q")
            deadline = time.time() + 5
            while time.time() < deadline and self.proc.poll() is None:
                self.drain(0.1)
        try:
            return self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            return self.proc.wait(timeout=3)

    def close(self):
        for fd in (self.master, self.slave):
            if fd >= 0:
                try:
                    os.close(fd)
                except OSError:
                    pass
        self.master = -1
        self.slave = -1


def ps_field(pid, fmt):
    result = subprocess.run(
        ["ps", "-o", fmt + "=", "-p", str(pid)],
        capture_output=True,
        text=True,
        timeout=10,
    )
    return result.stdout.strip()


def ps_rss_kib(pid):
    text = ps_field(pid, "rss")
    try:
        return int(text) / 1024.0
    except ValueError:
        return None


def ps_cpu_seconds(pid):
    """Parse ps TIME ([dd-]hh:mm:ss.ss) into seconds."""
    text = ps_field(pid, "time")
    if not text:
        return None
    days = 0.0
    if "-" in text:
        day_part, text = text.split("-", 1)
        days = int(day_part) * 86400
    parts = text.split(":")
    try:
        if len(parts) == 3:
            h, m, s = parts
            return days + int(h) * 3600 + int(m) * 60 + float(s)
        if len(parts) == 2:
            m, s = parts
            return days + int(m) * 60 + float(s)
        return days + float(text)
    except ValueError:
        return None


def measure_git_rss(repo):
    fmt = ("--format=%x1e%H%x1f%h%x1f%an%x1f%ct%x1f%D%x1f%s")
    argv = [
        "git", "--no-pager", "log", fmt, "--color=never", "--no-ext-diff",
        "--no-textconv", "--encoding=UTF-8", "--max-count=500", "--all",
    ]
    time_bin = "/usr/bin/time"
    if not os.path.exists(time_bin):
        return None, "no /usr/bin/time available"
    if sys.platform == "darwin":
        args = [time_bin, "-l"] + argv
        result = subprocess.run(args, cwd=repo, capture_output=True, text=True,
                                timeout=30)
        for line in result.stderr.splitlines():
            if "maximum resident set size" in line:
                try:
                    # macOS format: "<bytes>  maximum resident set size"
                    return int(line.split()[0]) / (1024 * 1024), \
                        "macOS /usr/bin/time -l (max resident)"
                except (ValueError, IndexError):
                    pass
        return None, "could not parse macOS time -l output"
    args = [time_bin, "-v"] + argv
    result = subprocess.run(args, cwd=repo, capture_output=True, text=True,
                            timeout=30)
    for line in result.stderr.splitlines():
        if "Maximum resident set size" in line:
            try:
                return int(line.rsplit(" ", 1)[-1]) / 1024.0, \
                    "GNU time -v (max resident, KiB->MiB)"
            except ValueError:
                pass
    return None, "could not parse GNU time -v output"


def main():
    if not os.path.exists(BIN):
        print("binary not found: %s" % BIN)
        return 2
    tmp = tempfile.mkdtemp(prefix="prettygit-bench-")
    repo = os.path.join(tmp, "repo")
    print("fixture: %d commits at %s" % (N_COMMITS, repo))
    print("binary: %s" % BIN)
    try:
        make_fixture(repo)
        size_bytes = os.path.getsize(BIN)
        size_mib = size_bytes / (1024 * 1024)
        print("binary size: %d bytes (%.3f MiB)  target < 1 MiB: %s"
              % (size_bytes, size_mib, "PASS" if size_mib < 1 else "MISS"))

        git_version = subprocess.run(
            ["git", "--version"], capture_output=True, text=True).stdout.strip()
        print("git: %s" % git_version)
        print("platform: %s" % sys.platform)

        incomplete_diff_measurements = False
        first_frame = []
        key_latency = []
        viewer_rss = []
        idle_cpu = None
        newest = ("commit-%04d" % (N_COMMITS - 1)).encode()

        for run_index in range(RUNS):
            session = PtyRun(repo)
            started = time.monotonic()
            found, _ = session.read_until(newest)
            elapsed_ms = (time.monotonic() - started) * 1000.0
            if not found:
                print("run %d: newest commit never appeared" % run_index)
                session.quit()
                session.close()
                continue
            first_frame.append(elapsed_ms)
            rss = ps_rss_kib(session.proc.pid)
            if rss is not None:
                viewer_rss.append(rss)
            if run_index == 0:
                cpu0 = ps_cpu_seconds(session.proc.pid)
                time.sleep(2.0)
                cpu1 = ps_cpu_seconds(session.proc.pid)
                if cpu0 is not None and cpu1 is not None:
                    idle_cpu = max(0.0, (cpu1 - cpu0) / 2.0 * 100.0)
                session.drain(0.2)
            else:
                session.drain(0.25)
            # Key-to-output latency (includes pty harness scheduling).
            # 'j' is redraw-only; 'r' additionally re-runs the Git query.
            for key in (b"j", b"r"):
                t0 = time.monotonic()
                os.write(session.master, key)
                if session.wait_any_output(timeout=5):
                    key_latency.append(
                        (key.decode(), (time.monotonic() - t0) * 1000.0))
                session.drain(0.25)
            session.quit()
            session.close()

        if first_frame:
            med = statistics.median(first_frame)
            print("first frame (spawn->newest commit, %d runs): median %.1f ms,"
                  " min %.1f ms, max %.1f ms  target < 100 ms: %s"
                  % (len(first_frame), med, min(first_frame), max(first_frame),
                     "PASS" if med < 100 else "MISS"))
        if viewer_rss:
            med = statistics.median(viewer_rss)
            print("viewer RSS idle on first page (ps): median %.2f MiB"
                  "  target < 10 MiB: %s"
                  % (med, "PASS" if med < 10 else "MISS"))
        if idle_cpu is not None:
            print("idle CPU (2 s, ps times): %.2f%%  target near 0%%: %s"
                  % (idle_cpu, "PASS" if idle_cpu < 1.0 else "MISS"))
        else:
            print("idle CPU: unavailable (ps time parse failed)")
        for label in ("j", "r"):
            samples = [ms for name, ms in key_latency if name == label]
            if samples:
                med = statistics.median(samples)
                what = ("redraw only" if label == "j"
                        else "refresh incl. Git query")
                print("key->output latency via pty (%s %s, %d samples):"
                      " median %.1f ms, min %.1f ms"
                      "  (includes harness scheduling)"
                      % (label, what, len(samples), med, min(samples)))

        git_rss, git_method = measure_git_rss(repo)
        if git_rss is not None:
            print("git subprocess RSS (equivalent first-page query): %.2f MiB"
                  " [%s]" % (git_rss, git_method))
        else:
            print("git subprocess RSS: unavailable [%s]" % git_method)
        # Status view on a large untracked file list (v0.2): the model is
        # bounded by a 16 MiB git-status output cap and 250,000 grouped
        # entries (src/status_query.h, src/status_model.h).
        # Files go in the root: an untracked directory would collapse to a
        # single entry under --untracked-files=normal.
        for i in range(5000):
            with open(os.path.join(repo, "file-%05d.txt" % i), "w") as fh:
                fh.write("default-first-entry-marker\n" if i == 0
                         else "x\n")
        status_rss = []
        status_first = []
        for _ in range(3):
            session = PtyRun(repo, ["status"])
            started = time.monotonic()
            found, _ = session.read_until(b"file-00000.txt")
            if found:
                status_first.append((time.monotonic() - started) * 1000.0)
                rss = ps_rss_kib(session.proc.pid)
                if rss is not None:
                    status_rss.append(rss)
            session.quit()
            session.close()
        if status_rss:
            print("status viewer RSS (5,000 untracked entries, ps):"
                  " median %.2f MiB, first frame median %.1f ms"
                  % (statistics.median(status_rss),
                     statistics.median(status_first)))

        # Diff highlighting on/off (v0.3): one tracked TypeScript file with
        # every third line changed; measure spawn to first changed line.
        bench_env = dict(os.environ)
        bench_env.update({
            "GIT_AUTHOR_NAME": "Bench Author",
            "GIT_AUTHOR_EMAIL": "bench@example.com",
            "GIT_COMMITTER_NAME": "Bench Author",
            "GIT_COMMITTER_EMAIL": "bench@example.com",
        })

        def gitrun(*args):
            subprocess.run(["git"] + list(args), cwd=repo, env=bench_env,
                           capture_output=True, check=True, timeout=30)

        src_path = os.path.join(repo, "src.ts")
        with open(src_path, "w") as fh:
            for i in range(600):
                fh.write("const v%d = %d;\n" % (i, i))
        gitrun("add", "src.ts")
        gitrun("commit", "-q", "-m", "bench src")
        with open(src_path, "w") as fh:
            for i in range(600):
                if i % 3 == 0:
                    fh.write("const changed-%04d = true; // highlight\n" % i)
                else:
                    fh.write("const v%d = %d;\n" % (i, i))
        # Default behaviour is measured separately: with untracked files
        # enabled, the first sorted entry (file-00000.txt) is selected instead
        # of src.ts, so its own preview marker is the expected first frame.
        def measure_diff_series(label, args, marker, runs=3, timeout=10.0):
            times = []
            missing = []
            for run in range(runs):
                session = PtyRun(repo, args)
                try:
                    started = time.monotonic()
                    found, _ = session.read_until(marker, timeout=timeout)
                    if found:
                        times.append((time.monotonic() - started) * 1000.0)
                    else:
                        missing.append(
                            "run %d/%d: marker %r not shown within %.1f s"
                            % (run + 1, runs, marker.decode("utf-8", "replace"),
                               timeout))
                finally:
                    session.quit()
                    session.close()
            if missing:
                print("diff first frame (%s): FAIL incomplete series %d/%d; %s"
                      % (label, len(times), runs, "; ".join(missing)))
                return times, False
            print("diff first frame (%s, %d/%d samples): median %.1f ms,"
                  " min %.1f ms, max %.1f ms"
                  % (label, len(times), runs, statistics.median(times),
                     min(times), max(times)))
            return times, True

        default_times, default_ok = measure_diff_series(
            "default selection with untracked", ["diff"],
            b"default-first-entry-marker")
        _ = default_times
        # Isolated TypeScript case: --no-untracked plus an explicit src.ts
        # pathspec in both highlighting variants; wait for the patch marker.
        diff_series_ok = True
        for label, args in (
                ("highlighted", ["diff", "--no-untracked", "--", "src.ts"]),
                ("no-highlight", ["diff", "--no-untracked", "--no-highlight",
                                  "--", "src.ts"])):
            times, ok = measure_diff_series(label + ", src.ts", args,
                                            b"changed-")
            _ = times
            diff_series_ok = diff_series_ok and ok
        if not (default_ok and diff_series_ok):
            incomplete_diff_measurements = True

        # Commit inspector (v0.4): show HEAD on the 620-commit fixture.
        insp_times = []
        insp_rss = []
        for _ in range(3):
            session = PtyRun(repo, ["show", "HEAD"])
            started = time.monotonic()
            found, _ = session.read_until(b"bench src")
            if found:
                insp_times.append((time.monotonic() - started) * 1000.0)
                rss = ps_rss_kib(session.proc.pid)
                if rss is not None:
                    insp_rss.append(rss)
            session.quit()
            session.close()
        if insp_times:
            print("inspector first frame (show HEAD, median of %d): %.1f ms,"
                  " RSS median %.2f MiB"
                  % (len(insp_times), statistics.median(insp_times),
                     statistics.median(insp_rss) if insp_rss else float("nan")))

        print("note: viewer and git RSS are measured separately; a sampled")
        print("process-tree peak was not captured (git child exits before")
        print("the first frame is rendered).")
        if KEEP:
            print("fixture kept at %s" % repo)
        else:
            tmp = tmp  # cleaned in finally
        if incomplete_diff_measurements:
            print("FAIL: incomplete diff measurement series (see rows above)")
            return 1
        return 0
    finally:
        if not KEEP:
            import shutil
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
