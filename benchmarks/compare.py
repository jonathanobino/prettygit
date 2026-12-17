"""Compare the native Hunk executable with the tagged PrettyGit release."""
import json
import os
import platform
import sys
import tempfile
import time
from pathlib import Path

from history import (RUNS, WARMUPS, build, fixtures, output, ps_cpu_seconds,
                     settle, timed, viewer)


def run(binary, hunk, repos):
    log, _, patch = repos
    m = {}
    args = ["log", "--all"] if hunk else ["log", "--group-by-day"]
    with viewer(binary, log, args, b"commit-0619", m, "log") as s:
        cpu = ps_cpu_seconds(s.proc.pid)
        start = time.monotonic()
        time.sleep(.25)
        end = ps_cpu_seconds(s.proc.pid)
        m["idle_pct"] = 100 * (end - cpu) / (time.monotonic() - start)
        settle(s)
        m["move_ms"] = timed(s, b"j")
        timed(s, b"/")
        timed(s, b"commit-0400")
        m["search_ms"] = timed(s, b"\r", b"0400 regular")
        os.write(s.master, b"\x1b")
        time.sleep(.2)
        settle(s)
        m["paging_ms"] = timed(s, b"G", b"xxxxxxxxxxxx")
    for name, cols in [("unified", 100), ("split", 160)]:
        args = ["diff", "--mode", name] if hunk else ["diff"]
        with viewer(binary, patch, args, b"changed0", m, name, cols) as s:
            timed(s, b"G" if hunk else b"\tG", b"lastHunk")
            time.sleep(.15)
            settle(s)
            m[name + "_page_ms"] = timed(s, b"[" if hunk else b"\x1b[5~")
    with viewer(binary, patch, ["show", "HEAD"], b"inspect fixture", m, "show"):
        pass
    if None in m.values():
        raise RuntimeError("Missing RSS")
    return {k: round(v, 5) for k, v in m.items()}


def main():
    hunk = Path(sys.argv[1]).resolve(strict=True)
    dest = Path(sys.argv[2]).absolute()
    if dest.exists():
        raise SystemExit("Choose a new report path")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        os.environ.update(HOME=tmp, XDG_CONFIG_HOME=tmp, TZ="UTC",
                          LC_ALL="en_US.UTF-8" if sys.platform == "darwin" else "C.UTF-8",
                          GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
        pg, rev = build(work, "release", "refs/tags/v0.8.0")
        repos = fixtures(work)
        report = {"platform": [platform.system(), platform.release(), platform.machine()],
                  "git": output("git", "--version"), "prettygit": rev,
                  "hunk": output(str(hunk), "--version"), "warmups": WARMUPS,
                  "bytes": [pg.stat().st_size, hunk.stat().st_size],
                  "samples": {"prettygit": [], "hunk": []}}
        for i in range(WARMUPS + RUNS):
            print("round", i + 1, flush=True)
            for name in (["prettygit", "hunk"] if i % 2 == 0 else ["hunk", "prettygit"]):
                values = run(hunk if name == "hunk" else pg, name == "hunk", repos)
                if i >= WARMUPS:
                    report["samples"][name].append(values)
        with dest.open("x") as f:
            json.dump(report, f, indent=2)
            f.write("\n")


if __name__ == "__main__":
    main()
