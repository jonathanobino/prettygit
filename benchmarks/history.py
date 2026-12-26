"""Run the same PTY workloads against trusted local PrettyGit milestone tags."""
import argparse
import json
import os
import platform
import select
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path

from bench import PtyRun, make_fixture, measure_git_rss, ps_cpu_seconds, ps_rss_kib

ROOT = Path(__file__).resolve().parents[1]
FLAGS = "-std=c17 -O2 -g -Wall -Wextra"
WARMUPS = 3
RUNS = 20


def output(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True, timeout=30).strip()


def build(work, tag, ref):
    dest = work / tag
    dest.mkdir()
    rev = output("git", "rev-parse", "--verify", "--end-of-options", ref + "^{commit}")
    with tempfile.TemporaryFile() as archive:
        subprocess.run(["git", "archive", rev, "Makefile", "src"], cwd=ROOT,
                       stdout=archive, check=True, timeout=30)
        archive.seek(0)
        subprocess.run(["tar", "-xf", "-"], cwd=dest, stdin=archive,
                       check=True, timeout=30)
    subprocess.run(["make", "-s", "-j4", "release", "CC=cc", "CFLAGS=" + FLAGS],
                   cwd=dest, check=True, timeout=120)
    return dest / "prettygit", rev


def fixtures(work):
    log = make_fixture(work / "log")
    status = work / "status"
    diff = work / "patch"
    for repo in (status, diff):
        repo.mkdir()
        subprocess.run(["git", "init", "-q", "-b", "main"], cwd=repo, check=True)
    for i in range(5000):
        (status / ("file-%05d.txt" % i)).write_text("x\n")
    path = diff / "sample.ts"
    lines = ["const v%d = 0;\n" % i for i in range(12000)]
    path.write_text("".join(lines))
    subprocess.run(["git", "add", "sample.ts"], cwd=diff, check=True)
    subprocess.run(["git", "-c", "user.name=Bench", "-c", "user.email=b@example.com",
                    "commit", "-qm", "inspect fixture"], cwd=diff, check=True)
    for i in range(0, len(lines), 12):
        lines[i] = "const changed%d = 1;\n" % i
    lines[-12] = "const lastHunk = 1;\n"
    path.write_text("".join(lines))
    return log, status, diff


def settle(s):
    deadline = time.monotonic() + 3
    while select.select([s.master], [], [], 0.015)[0]:
        if not os.read(s.master, 65536) or time.monotonic() > deadline:
            raise RuntimeError("viewer closed or failed to settle")


def expect(s, marker):
    found, data = s.read_until(marker, timeout=5)
    if not found:
        raise RuntimeError("missing %r, last bytes %r" % (marker, data[-120:]))


def timed(s, keys, marker=None):
    start = time.monotonic()
    os.write(s.master, keys)
    if marker:
        expect(s, marker)
    elif not s.wait_any_output(timeout=5):
        raise RuntimeError("no response to %r" % keys)
    elapsed = (time.monotonic() - start) * 1000
    settle(s)
    return elapsed


@contextmanager
def viewer(binary, repo, args, marker, metrics, name, cols=80):
    start = time.monotonic()
    s = PtyRun(repo, args, binary=binary, cols=cols, lines=24 if cols == 80 else 30)
    try:
        expect(s, marker)
        metrics[name + "_ms"] = (time.monotonic() - start) * 1000
        settle(s)
        metrics[name + "_mib"] = ps_rss_kib(s.proc.pid)
        yield s
        os.write(s.master, b"q")
        # Drain the alternate-screen teardown before waiting for process exit.
        expect(s, b"1049l")
        if s.proc.wait(timeout=5):
            raise RuntimeError("unclean exit")
    finally:
        if s.proc.poll() is None:
            s.proc.kill()
            s.proc.wait()
        s.close()


def sample(binary, minor, repos):
    log, status, diff = repos
    m = {}
    with viewer(binary, log, ["log", "--group-by-day"], b"commit-0619", m, "log") as s:
        cpu = ps_cpu_seconds(s.proc.pid)
        start = time.monotonic()
        time.sleep(0.25)
        end_cpu = ps_cpu_seconds(s.proc.pid)
        m["idle_pct"] = 100 * (end_cpu - cpu) / (time.monotonic() - start)
        m["move_ms"] = timed(s, b"j")
        m["days_off_ms"] = timed(s, b"d", b"Day grouping off")
        m["search_ms"] = timed(s, b"/commit-0400\r", b"1 match")
        timed(s, b"\x1b", b"cleared")
        m["paging_ms"] = timed(s, b"G", b"xxxxxxxxxxxx")
    with viewer(binary, log, ["log", "--graph", "--group-by-day"],
                b"commit-0619", m, "graph") as s:
        m["graph_move_ms"] = timed(s, b"j")
    if minor >= 2:
        with viewer(binary, status, ["status"], b"file-00000.txt", m, "status"):
            pass
    if minor >= 3:
        for cols, name, args in [(100, "unified", ["diff"]),
                                 (100, "plain", ["diff", "--no-highlight"]),
                                 (160, "split", ["diff"])]:
            with viewer(binary, diff, args, b"changed0", m, name, cols) as s:
                timed(s, b"\tG", b"lastHunk")
                m[name + "_page_ms"] = timed(s, b"\x1b[5~")
    if minor >= 4:
        with viewer(binary, diff, ["show", "HEAD"], b"inspect fixture", m, "show"):
            pass
    if None in m.values():
        raise RuntimeError("missing memory sample")
    return m


# Minor series in order, with the scenario level each shipped at: status
# needs level 2, diff 3 and the inspector 4. Series with no tags yet are
# skipped by default selection.
SERIES = ([("v0.%d" % n, min(n, 4)) for n in range(1, 10)] +
          [("v1.%d" % n, 4) for n in range(0, 4)])


def newest_patch(series):
    tags = [t for t in output("git", "tag", "-l", series + ".*").splitlines() if t]
    if not tags:
        return None
    tags.sort(key=lambda t: tuple(int(p) for p in t[1:].split(".")))
    return tags[-1]


def select_versions(args):
    if args.since:
        series = [s for s, _ in SERIES]
        if args.since not in series:
            raise parser_error(args, "--since must be one of " + ", ".join(series))
        versions = {}
        for name, level in SERIES[series.index(args.since):]:
            tag = newest_patch(name)
            if tag is None:
                raise parser_error(args, "no tags found for " + name)
            versions[tag] = level
        last_level = versions and list(versions.values())[-1]
    elif args.through:
        series = [s for s, _ in SERIES]
        if args.through not in series:
            raise parser_error(args, "--through must be one of " + ", ".join(series))
        upto = series.index(args.through) + 1
        chosen = SERIES[:upto]
        # Each milestone is benchmarked at its newest patch release.
        versions = {}
        for name, level in chosen:
            tag = newest_patch(name)
            if tag is None:
                raise parser_error(args, "no tags found for " + name)
            versions[tag] = level
        last_level = chosen[-1][1]
    elif args.last is not None:
        # Legacy behaviour: v0.1.0..v0.<last>.0, final milestone at its
        # newest patch release.
        versions = {"v0.%d.0" % n: n for n in range(1, args.last + 1)}
        tag = newest_patch("v0.%d" % args.last)
        if tag and tag != "v0.%d.0" % args.last:
            del versions["v0.%d.0" % args.last]
            versions[tag] = args.last
        last_level = args.last
    else:
        versions = {}
        last_level = 4
        for name, level in SERIES:
            tag = newest_patch(name)
            if tag is not None:
                versions[tag] = level
                last_level = level
    if args.candidate:
        versions["candidate"] = last_level + 1
    return versions


def parser_error(args, message):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.error(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new JSON report")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--through", help="measure milestones up to this series "
                                         "(e.g. v1.3), each at its newest patch release; "
                                         "default is every tagged series")
    group.add_argument("--last", type=int, choices=range(1, 10),
                       help="legacy: measure v0.1.0 through v0.<n>, final at newest patch")
    group.add_argument("--since", help="measure only series from this one onward "
                                       "(e.g. v1.0), each at its newest patch release")
    parser.add_argument("--candidate", help="also measure a trusted commit before tagging it")
    parser.add_argument("--merge", type=Path, help="prepend builds from an earlier "
                                                   "history JSON (e.g. the published v0.9 run) "
                                                   "instead of re-measuring those series")
    args = parser.parse_args()
    if args.output.exists():
        parser.error("output already exists")
    os.environ.update(LC_ALL="en_US.UTF-8" if sys.platform == "darwin" else "C.UTF-8",
                      GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", TZ="UTC")
    versions = select_versions(args)
    report = dict(platform=[platform.system(), platform.release(), platform.machine()],
                  compiler=output("cc", "--version").splitlines()[0], flags=FLAGS,
                  git=output("git", "--version"), warmups=WARMUPS, runs=RUNS,
                  git_peak_mib=[], builds={})
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        # Isolate the v1.3+ config lookup so runs measure the no-config path
        # regardless of the host's own configuration.
        xdg = work / "xdg-config"
        xdg.mkdir()
        os.environ["XDG_CONFIG_HOME"] = str(xdg)
        binaries = {}
        for tag in versions:
            ref = args.candidate if tag == "candidate" else "refs/tags/" + tag
            binaries[tag], rev = build(work, tag, ref)
            report["builds"][tag] = dict(commit=rev, bytes=binaries[tag].stat().st_size,
                                         samples=[])
        repos = fixtures(work)
        for i in range(WARMUPS + RUNS):
            print("round", i + 1, "of", WARMUPS + RUNS, flush=True)
            peak, method = measure_git_rss(repos[0])
            if peak is None:
                raise RuntimeError(method)
            if i >= WARMUPS:
                report["git_peak_mib"].append(peak)
            for tag in (versions if i % 2 == 0 else reversed(versions)):
                try:
                    values = sample(binaries[tag], versions[tag], repos)
                except Exception as exc:
                    raise RuntimeError("%s round %d" % (tag, i + 1)) from exc
                if i >= WARMUPS:
                    report["builds"][tag]["samples"].append(
                        {k: round(v, 5) for k, v in values.items()})
    if args.merge:
        old = json.loads(args.merge.read_text())
        overlap = set(old.get("builds", {})) & set(report["builds"])
        if overlap:
            parser.error("--merge builds already measured: " + ", ".join(sorted(overlap)))
        report["builds"] = {**old["builds"], **report["builds"]}
    with args.output.open("x") as f:
        json.dump(report, f, indent=2)
        f.write("\n")


if __name__ == "__main__":
    main()
