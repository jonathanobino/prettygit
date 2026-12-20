#!/usr/bin/env python3
"""Out-of-spec, one-off measurement: viewer peak RSS with a maximal diff.

Not part of the regular bench matrix (bench.py measures log/status/first
frame targets from SPEC section 10). This script answers a single
question: how much RAM does the viewer actually use when one file's
patch approaches the internal caps (16 MiB raw git output, 600,000
stored lines), and how much higher is the transient peak when a second
maximal file is loaded while the first is still installed.

Fixture: two ~600k-line files, every 8th line changed (spacing > 2*U3
keeps ~75k separate hunks, ~600k patch lines, ~13 MiB raw output -- the
16 MiB cap must NOT trip, or we would measure the error path instead).

Scenarios, release binary in a pty under /usr/bin/time -l (exact
process-lifetime max RSS, viewer only -- git children are separate
processes and are excluded):

  single   diff -- huge-a.txt      one maximal patch load + parse
  overlap  diff, then 'j' to the   second maximal patch loads while
           next file               the first is still installed
  baseline diff -- small.txt      viewer cost with a trivial patch

Usage: python3 benchmarks/diff_memory.py [path-to-prettygit]
       [--keep-fixture] [--runs N]
"""

import fcntl
import os
import pty
import select
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
import termios
import time

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./prettygit")
KEEP = "--keep-fixture" in sys.argv
RUNS = int(sys.argv[sys.argv.index("--runs") + 1]) if "--runs" in sys.argv \
    else 3
LINES_PER_FILE = 600000
CHANGE_EVERY = 8
RAW_DIFF_LIMIT = 15.2 * 1024 * 1024  # stay safely under the 16 MiB cap
TIME_BIN = "/usr/bin/time"
COLS, ROWS = 100, 30


def make_fixture(path):
    """Create the synthetic repo; returns the measured raw diff bytes."""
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

    def git(*args, input_text=None):
        return subprocess.run(
            ["git"] + list(args),
            cwd=path,
            env=env,
            input=input_text,
            capture_output=True,
            text=True,
            check=True,
            timeout=120,
        )

    git("init", "-q", "-b", "main", ".")

    def line_text(i):
        return "const v%06d = %d; // line" % (i, i)

    def write_base(name):
        with open(os.path.join(path, name), "w") as fh:
            fh.writelines(line_text(i) + "\n" for i in range(1,
                                                             lines + 1))

    def modify(name, tag):
        with open(os.path.join(path, name), "w") as fh:
            for i in range(1, lines + 1):
                if i % CHANGE_EVERY == 0:
                    fh.write("%s%06d = true; // changed\n" % (tag, i))
                else:
                    fh.write(line_text(i) + "\n")

    lines = LINES_PER_FILE
    for attempt in range(3):
        write_base("huge-a.txt")
        write_base("huge-b.txt")
        write_base("small.txt")
        with open(os.path.join(path, "small.txt"), "w") as fh:
            pass
        git("add", ".")
        git("commit", "-q", "-m", "bench base")
        # Recreate small.txt as a one-line change on top of the base.
        with open(os.path.join(path, "small.txt"), "w") as fh:
            fh.write("tiny change\n")
        modify("huge-a.txt", "changed-a-")
        modify("huge-b.txt", "changed-b-")
        raw = subprocess.run(
            ["git", "--no-pager", "diff", "-U3", "--", "huge-a.txt"],
            cwd=path, capture_output=True, check=True, timeout=120)
        raw_bytes = len(raw.stdout)
        patch_lines = sum(
            1 for line in raw.stdout.split(b"\n")
            if line[:1] in (b" ", b"+", b"-", b"\\", b"@"))
        if raw_bytes <= RAW_DIFF_LIMIT:
            return raw_bytes, lines, patch_lines
        lines = int(lines * RAW_DIFF_LIMIT / raw_bytes)
    return raw_bytes, lines, patch_lines


def set_winsize(fd, cols, lines):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", lines, cols,
                                                    0, 0))


class PtyRun:
    """Viewer under /usr/bin/time -l: stdin/stdout on the pty, the time
    report (which includes the max-RSS line) on a separate stderr file
    so it never mixes with TUI output."""

    def __init__(self, cwd, args, report_path):
        self.master, self.slave = pty.openpty()
        set_winsize(self.slave, COLS, ROWS)
        env = dict(os.environ)
        env.update({"TERM": "xterm-256color", "LANG": "en_US.UTF-8"})
        self.report = open(report_path, "w")
        self.proc = subprocess.Popen(
            [TIME_BIN, "-l", BIN] + list(args),
            cwd=cwd,
            stdin=self.slave,
            stdout=self.slave,
            stderr=self.report,
            env=env,
            start_new_session=True,
        )
        os.close(self.slave)
        self.slave = -1

    def read_until(self, needle, timeout=30.0):
        # ncurses interleaves attribute escapes inside words, so the
        # needle is searched in an incrementally ANSI-stripped stream.
        deadline = time.monotonic() + timeout
        clean = b""
        esc = 0  # escape state: 0 text, 1 ESC, 2 CSI, 3 OSC, 4 charset
        while time.monotonic() < deadline:
            r, _, _ = select.select([self.master], [], [], 0.1)
            if r:
                try:
                    data = os.read(self.master, 65536)
                except OSError:
                    break
                if not data:
                    break
                out = bytearray()
                for byte in data:
                    if esc == 0:
                        if byte == 0x1B:
                            esc = 1
                        else:
                            out.append(byte)
                    elif esc == 1:
                        if byte == ord("["):
                            esc = 2
                        elif byte == ord("]"):
                            esc = 3
                        elif byte in (ord("("), ord(")")):
                            esc = 4
                        else:
                            esc = 0
                    elif esc == 2:
                        if 0x40 <= byte <= 0x7E:
                            esc = 0
                    elif esc == 3:
                        if byte == 0x07:
                            esc = 0
                        elif byte == 0x1B:
                            esc = 1
                    elif esc == 4:
                        esc = 0
                clean += out
                if needle in clean:
                    return True, time.monotonic()
            if self.proc.poll() is not None:
                break
        return needle in clean, time.monotonic()

    def quit(self):
        if self.proc.poll() is None:
            os.write(self.master, b"q")
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and self.proc.poll() is None:
                self.drain(0.1)
        try:
            return self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            return self.proc.wait(timeout=5)

    def drain(self, seconds=0.2):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            r, _, _ = select.select([self.master], [], [], 0.05)
            if r:
                try:
                    if not os.read(self.master, 65536):
                        break
                except OSError:
                    break

    def close(self):
        for fd in (self.master,):
            if fd >= 0:
                try:
                    os.close(fd)
                except OSError:
                    pass
        self.master = -1
        self.report.close()

    def max_rss_mib(self):
        with open(self.report.name, "r") as fh:
            for line in fh:
                if "maximum resident set size" in line:
                    try:
                        return int(line.split()[0]) / (1024 * 1024)
                    except (ValueError, IndexError):
                        pass
        return None


def main():
    if not os.path.exists(BIN):
        print("binary not found: %s" % BIN)
        return 2
    tmp = tempfile.mkdtemp(prefix="prettygit-diffmem-")
    repo = os.path.join(tmp, "repo")
    print("binary: %s" % BIN)
    print("fixture: %s" % repo)
    try:
        raw_bytes, lines, patch_lines = make_fixture(repo)
        print("fixture: %d lines per file, raw diff for huge-a.txt:"
              " %.2f MiB (cap 16 MiB: %s), patch lines: %d"
              % (lines, raw_bytes / (1024 * 1024),
                 "OK" if raw_bytes < 16 * 1024 * 1024 else "TRIPPED",
                 patch_lines))
        results = {"single": [], "overlap": [], "baseline": []}
        runs_per_scenario = RUNS

        for run_index in range(runs_per_scenario):
            # single: one maximal patch loads and parses.
            report = os.path.join(tmp, "single-%d.txt" % run_index)
            session = PtyRun(repo, ["diff", "--", "huge-a.txt"], report)
            started = time.monotonic()
            found, _ = session.read_until(b"changed-a-000008")
            load_ms = (time.monotonic() - started) * 1000.0 if found else None
            session.drain(0.3)
            session.quit()
            peak = session.max_rss_mib()
            session.close()
            if peak is not None:
                results["single"].append((peak, load_ms))

            # overlap: A installed, then 'j' loads B (focus is the file
            # list by default at COLS >= 80).
            report = os.path.join(tmp, "overlap-%d.txt" % run_index)
            session = PtyRun(repo, ["diff"], report)
            found, _ = session.read_until(b"changed-a-000008")
            if found:
                os.write(session.master, b"j")
                found, _ = session.read_until(b"changed-b-000008")
            session.drain(0.3)
            session.quit()
            peak = session.max_rss_mib()
            session.close()
            if peak is not None:
                results["overlap"].append((peak, 0.0))

            # baseline: viewer cost with a trivial patch.
            report = os.path.join(tmp, "baseline-%d.txt" % run_index)
            session = PtyRun(repo, ["diff", "--", "small.txt"], report)
            session.read_until(b"tiny change")
            session.drain(0.3)
            session.quit()
            peak = session.max_rss_mib()
            session.close()
            if peak is not None:
                results["baseline"].append((peak, 0.0))

        for label in ("baseline", "single", "overlap"):
            peaks = [p for p, _ in results[label]]
            if not peaks:
                print("%s: no samples" % label)
                continue
            text = ("%s peak RSS (%d runs): median %.2f MiB, max %.2f MiB"
                    % (label, len(peaks), statistics.median(peaks),
                       max(peaks)))
            if label == "single" and results["single"]:
                loads = [ms for _, ms in results["single"]]
                text += ", patch-load %.0f ms (median)" \
                        % statistics.median(loads)
            if label in ("single", "overlap") and results["baseline"]:
                base = statistics.median(
                    [p for p, _ in results["baseline"]])
                text += ", delta vs baseline %.2f MiB" \
                        % (statistics.median(peaks) - base)
            print(text)
        return 0
    finally:
        if KEEP:
            print("fixture kept at %s" % repo)
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
