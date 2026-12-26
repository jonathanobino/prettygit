"""Generate Markdown tables and an SVG chart from a history.py run."""
import json
import math
import statistics
import sys
from pathlib import Path

METRICS = {
    "log_ms": "Log startup (ms)",
    "log_mib": "Log RSS (MiB)",
    "idle_pct": "Idle CPU (%)",
    "move_ms": "Log j (ms)",
    "days_off_ms": "Disable grouping (ms)",
    "search_ms": "Local search (ms)",
    "paging_ms": "End across pages (ms)",
    "graph_ms": "Graph startup (ms)",
    "graph_mib": "Graph RSS (MiB)",
    "graph_move_ms": "Graph j (ms)",
    "status_ms": "Status startup (ms)",
    "status_mib": "Status RSS (MiB)",
    "unified_ms": "Unified startup (ms)",
    "unified_mib": "Unified RSS (MiB)",
    "unified_page_ms": "Unified PageUp (ms)",
    "plain_ms": "Unified startup, syntax off (ms)",
    "plain_mib": "Unified RSS, syntax off (MiB)",
    "plain_page_ms": "Unified PageUp, syntax off (ms)",
    "split_ms": "Side-by-side startup (ms)",
    "split_mib": "Side-by-side RSS (MiB)",
    "split_page_ms": "Side-by-side PageUp (ms)",
    "show_ms": "Inspector startup (ms)",
    "show_mib": "Inspector RSS (MiB)",
}


def stats(values):
    q1, _, q3 = statistics.quantiles(values, method="inclusive")
    return (statistics.median(values), sorted(values)[math.ceil(.95 * len(values)) - 1],
            q3 - q1)


def summarize(data):
    summary = {}
    for tag, build in data["builds"].items():
        rows = build["samples"]
        keys = set(rows[0])
        if len(rows) != data["runs"] or not keys <= METRICS.keys() or any(
                set(row) != keys for row in rows):
            raise ValueError("inconsistent results for " + tag)
        summary[tag] = {k: stats([row[k] for row in rows]) for k in keys}
    return summary


def tables(data, summary, filename):
    def row(label, values):
        return "| " + " | ".join([label, *values]) + " |"

    lines = ["# Historical measurements", "",
             "See [method and interpretation](../BENCHMARKS.md) and "
             "[raw samples](%s)." % filename]
    for i, heading in enumerate(["Median", "P95", "Interquartile range"]):
        lines.extend(["", "## " + heading, "", row("Measure", summary),
                      row("---", ["---:"] * len(summary))])
        if i == 0:
            lines.append(row("Binary (bytes)", [str(b["bytes"]) for b in data["builds"].values()]))
        for metric, label in METRICS.items():
            lines.append(row(label, ["%.2f" % s[metric][i] if metric in s else "N/A"
                                     for s in summary.values()]))
    lines.extend(["", "## Git subprocess", "",
                  "Equivalent first-page query, peak RSS in MiB. Median %.2f, "
                  "P95 %.2f, IQR %.2f." % stats(data["git_peak_mib"])])
    return "\n".join(lines) + "\n"


def chart(summary):
    plot = max(370, (len(summary) - 1) * 38)
    width = 54 + plot + 36 + 54 + plot + 24
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} 320">',
             f'<rect width="{width}" height="320" rx="12" fill="#171926"/>',
             '<g font-family="system-ui,sans-serif" fill="#edf1ff" font-size="13">']
    for panel, (title, metrics) in enumerate([
        ("Median navigation latency (ms)", ["move_ms", "unified_page_ms", "split_page_ms"]),
        ("Median viewer RSS (MiB)", ["log_mib", "unified_mib", "split_mib"]),
    ]):
        left = 54 + panel * (plot + 90)
        top = math.ceil(max(s[k][0] for s in summary.values() for k in metrics if k in s))
        parts.append(f'<text x="{left}" y="32" font-size="17">{title}</text>')
        for tick in range(5):
            y = 252 - tick * 42
            parts.append(f'<path d="M{left} {y}h{plot}" stroke="#424863"/>')
            parts.append(f'<text x="{left-9}" y="{y+4}" text-anchor="end">{top*tick/4:g}</text>')
        xs = [left + plot * i / max(1, len(summary)-1) for i in range(len(summary))]
        for x, tag in zip(xs, summary):
            label = "RC" if tag == "candidate" else tag[:-2]
            parts.append(f'<text x="{x}" y="280" text-anchor="middle">{label}</text>')
        for j, (key, color, label) in enumerate(zip(metrics,
                ["#68d6ff", "#ffcb7d", "#bfa2ff"], ["Log", "Unified", "Side-by-side"])):
            points = [(x, 252 - s[key][0] * 168 / top)
                      for x, s in zip(xs, summary.values()) if key in s]
            if not points:
                continue
            coords = " ".join("%.1f,%.1f" % point for point in points)
            parts.append(f'<text x="{left+j*115}" y="60" fill="{color}">{label}</text>')
            parts.append(f'<polyline points="{coords}" stroke="{color}" stroke-width="2.5" fill="none"/>')
            for x, y in points:
                parts.append(f'<circle cx="{x}" cy="{y}" r="4" fill="{color}"/>')
    return "\n".join(parts + ["</g></svg>", ""])


if __name__ == "__main__":
    source = Path(sys.argv[1])
    data = json.loads(source.read_text())
    summary = summarize(data)
    source.with_suffix(".md").write_text(tables(data, summary, source.name))
    source.with_suffix(".svg").write_text(chart(summary))
