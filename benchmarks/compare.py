"""Compare PrettyGit with the native Hunk and Lazygit executables."""
import json
import os
import platform
import re
import select
import sys
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path

from bench import PtyRun, ps_rss_kib
from history import (RUNS, WARMUPS, build, fixtures, output, ps_cpu_seconds,
                     settle, timed, viewer)

LAZYGIT_CONFIG = "disableStartupPopups: true\nupdate:\n  method: never\n"
ANSI_ESCAPE = re.compile(
    rb"\x1b\][^\x07]*(?:\x07|\x1b\\)|\x1b\[[0-9;?]*[ -/]*[@-~]|"
    rb"\x1b[()][A-Za-z0-9]")


def strip_ansi(data):
    return ANSI_ESCAPE.sub(b"", data)


def expect_lazygit(session, marker, timeout=5):
    deadline = time.monotonic() + timeout
    buffer = bytearray()
    while time.monotonic() < deadline:
        ready, _, _ = select.select([session.master], [], [], 0.05)
        if ready:
            try:
                chunk = os.read(session.master, 65536)
            except OSError:
                break
            if not chunk:
                break
            buffer.extend(chunk)
            if marker in strip_ansi(bytes(buffer)):
                return
        if session.proc.poll() is not None:
            break
    raise RuntimeError("missing %r in lazygit output, last text %r" %
                       (marker, strip_ansi(bytes(buffer))[-120:]))


def timed_lazygit(session, keys, marker=None):
    start = time.monotonic()
    os.write(session.master, keys)
    if marker is not None:
        expect_lazygit(session, marker)
    elif not session.wait_any_output(timeout=5):
        raise RuntimeError("no response to %r" % keys)
    elapsed = (time.monotonic() - start) * 1000
    settle(session)
    return elapsed


def quit_lazygit(session):
    os.write(session.master, b"q")
    data = bytearray()
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and session.proc.poll() is None:
        ready, _, _ = select.select([session.master], [], [], 0.05)
        if ready:
            try:
                chunk = os.read(session.master, 65536)
            except OSError:
                break
            if not chunk:
                break
            data.extend(chunk)
    while select.select([session.master], [], [], 0.02)[0]:
        try:
            chunk = os.read(session.master, 65536)
        except OSError:
            break
        if not chunk:
            break
        data.extend(chunk)
    if session.proc.wait(timeout=5):
        raise RuntimeError("unclean exit")
    if b"1049l" not in data:
        raise RuntimeError("missing terminal restore")


@contextmanager
def lazy_viewer(binary, config, repo, args, marker, metrics, name, cols=80):
    start = time.monotonic()
    session = PtyRun(repo, ["--use-config-file", str(config)] + args,
                     binary=binary, cols=cols,
                     lines=24 if cols == 80 else 30, controlling_tty=True)
    try:
        expect_lazygit(session, marker)
        metrics[name + "_ms"] = (time.monotonic() - start) * 1000
        settle(session)
        metrics[name + "_mib"] = ps_rss_kib(session.proc.pid)
        yield session
        quit_lazygit(session)
    finally:
        if session.proc.poll() is None:
            session.proc.kill()
            session.proc.wait()
        session.close()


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


def run_lazygit(binary, config, repos):
    log, _, patch = repos
    m = {}
    with lazy_viewer(binary, config, log, ["log"], b"commit-0619",
                     m, "log") as s:
        cpu = ps_cpu_seconds(s.proc.pid)
        start = time.monotonic()
        time.sleep(.25)
        end = ps_cpu_seconds(s.proc.pid)
        m["idle_pct"] = 100 * (end - cpu) / (time.monotonic() - start)
        settle(s)
        m["move_ms"] = timed_lazygit(s, b"j")
        timed_lazygit(s, b"/")
        timed_lazygit(s, b"commit-0400")
        m["search_ms"] = timed_lazygit(s, b"\r", b"matches for")
        os.write(s.master, b"\x1b")
        time.sleep(.2)
        settle(s)
        m["paging_ms"] = timed_lazygit(s, b">", b"xxxxxxxxxxxx")
    with lazy_viewer(binary, config, patch, ["log"], b"inspect", m, "show"):
        pass
    with lazy_viewer(binary, config, patch, [], b"changed0", m, "unified",
                     cols=100) as s:
        timed_lazygit(s, b"0")
        timed_lazygit(s, b">", b"lastHunk")
        m["unified_page_ms"] = timed_lazygit(s, b"h")
    if None in m.values():
        raise RuntimeError("Missing RSS")
    return {k: round(v, 5) for k, v in m.items()}


def main():
    if len(sys.argv) != 4:
        raise SystemExit("usage: compare.py HUNK LAZYGIT OUTPUT")
    hunk = Path(sys.argv[1]).resolve(strict=True)
    lazygit = Path(sys.argv[2]).resolve(strict=True)
    dest = Path(sys.argv[3]).absolute()
    if dest.exists():
        raise SystemExit("Choose a new report path")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        os.environ.update(HOME=tmp, XDG_CONFIG_HOME=tmp, TZ="UTC",
                          LC_ALL="en_US.UTF-8" if sys.platform == "darwin" else "C.UTF-8",
                          GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
        config = work / "lazygit.yml"
        config.write_text(LAZYGIT_CONFIG)
        pg, rev = build(work, "release", "refs/tags/v0.8.0")
        repos = fixtures(work)
        lazygit_version = output(str(lazygit), "--version")
        match = re.search(r"\bversion=([^,\s]+)", lazygit_version)
        if match:
            lazygit_version = match.group(1)
        report = {"platform": [platform.system(), platform.release(), platform.machine()],
                  "git": output("git", "--version"), "prettygit": rev,
                  "hunk": output(str(hunk), "--version"),
                  "lazygit": lazygit_version, "warmups": WARMUPS,
                  "bytes": [pg.stat().st_size, hunk.stat().st_size,
                            lazygit.stat().st_size],
                  "samples": {"prettygit": [], "hunk": [], "lazygit": []}}
        names = ["prettygit", "hunk", "lazygit"]
        for i in range(WARMUPS + RUNS):
            print("round", i + 1, flush=True)
            shift = i % len(names)
            order = names[shift:] + names[:shift]
            if (i // len(names)) % 2:
                order = list(reversed(order))
            for name in order:
                if name == "prettygit":
                    values = run(pg, False, repos)
                elif name == "hunk":
                    values = run(hunk, True, repos)
                else:
                    values = run_lazygit(lazygit, config, repos)
                if i >= WARMUPS:
                    report["samples"][name].append(values)
        with dest.open("x") as f:
            json.dump(report, f, indent=2)
            f.write("\n")


if __name__ == "__main__":
    main()
