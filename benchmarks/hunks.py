"""Measure warm unified and side-by-side navigation on a loaded patch."""
import os
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

from bench import PtyRun, ps_rss_kib, set_winsize


def measure(repo, cols, layout):
    session = PtyRun(repo, ["diff"])
    try:
        set_winsize(session.master, cols, 30)
        if not session.read_until(b"changed0")[0]:
            raise RuntimeError("patch unavailable")
        os.write(session.master, b"\tG")
        if not session.read_until(b"lastHunk")[0]:
            raise RuntimeError("end of patch unavailable")
        session.drain(0.3)
        samples = []
        rss = []
        for _ in range(7):
            start = time.monotonic()
            os.write(session.master, b"\x1b[5~")
            if not session.wait_any_output():
                raise RuntimeError("no response to PageUp")
            samples.append((time.monotonic() - start) * 1000)
            session.drain(0.1)
            memory = ps_rss_kib(session.proc.pid)
            if memory is not None:
                rss.append(memory)
        print("%dx30 PTY, %s, 1000 hunks, highlighted TS, PageUp near end, "
              "key to first output median of 7: %.2f ms, viewer RSS: %s"
              % (cols, layout, statistics.median(samples),
                 "%.2f MiB (median of 7)" % statistics.median(rss)
                 if len(rss) == 7 else "unavailable"))
    finally:
        session.quit()
        session.close()


with tempfile.TemporaryDirectory() as root:
    def git(*args):
        subprocess.run(["git", *args], cwd=root, check=True)

    git("init", "-q")
    path = Path(root) / "sample.ts"
    lines = ["const v%d = 0;\n" % i for i in range(12000)]
    path.write_text("".join(lines))
    git("add", "sample.ts")
    for i in range(0, len(lines), 12):
        lines[i] = "const changed%d = 1;\n" % i
    path.write_text("".join(lines))
    lines[-12] = "const lastHunk = 1;\n"
    path.write_text("".join(lines))
    measure(root, 100, "unified")
    measure(root, 160, "side-by-side")
