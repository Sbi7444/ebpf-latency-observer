"""Render standalone SVG charts ofsyscall histograms and metrics over time from JSONL captures."""
import argparse
from html import escape
import json
from pathlib import Path
import sys

BUCKETS = ["<10 µs", "10–100 µs", "100 µs–1 ms", "1–10 ms", "≥10 ms"]
COLORS = ["#16A34A", "#2866A1", "#EAB308", "#F97316", "#C91E37"]


def load_files(paths):
    series = []
    for path in paths:
        rows = [json.loads(line) for line in Path(path).read_text().splitlines() if line.strip()]
        if not rows:
            continue
        hist = [0] * 5
        for row in rows:
            for i, val in enumerate(row["syscall_duration_histogram"]):
                hist[i] += val
        series.append(dict(
            name=Path(path).stem,
            rows=rows,
            calls=sum(r["syscall_count"] for r in rows),
            errors=sum(r.get("syscall_errors", 0) for r in rows),
            hist=hist,
        ))
    if not series:
        raise SystemExit("No non-empty JSON captures supplied")
    return series


def spark_polyline(values, x0, y0, width, height, color):
    if not values:
        return ""
    peak = max(1.0, max(values))
    n = len(values)
    pts = []
    for i, val in enumerate(values):
        x = x0 + (width * i / max(1, n - 1)) if n > 1 else x0 + width / 2
        y = y0 + height - (height * val / peak)
        pts.append(f"{x:.1f},{y:.1f}")
    poly = f'<polyline fill="none" stroke="{color}" stroke-width="2" points="{" ".join(pts)}"/>'
    if n == 1:
        poly += f'<circle cx="{x0 + width/2:.1f}" cy="{y0 + height - height*values[0]/peak:.1f}" r="3.5" fill="{color}"/>'
    return poly


def render_svg(series, title):
    width = 960
    hist_h = 46 + 34 * len(series)
    panel_h = 128 * len(series)
    height = 96 + hist_h + panel_h
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" '
        f'width="{width}" height="{height}" font-family="system-ui,Segoe UI,sans-serif">',
        f'<rect width="{width}" height="{height}" fill="#EEE9DF"/>',
        f'<text x="28" y="38" font-size="20" font-weight="700" fill="#212126">{escape(title)}</text>',
        '<text x="28" y="58" font-size="12" fill="#61616D">'
        'Stacked duration-bucket composition and per-interval syscall / CPU / latency series</text>',
    ]
    # Legend for the 5 course buckets.
    lx = 28
    for label, color in zip(BUCKETS, COLORS):
        out.append(f'<rect x="{lx}" y="70" width="11" height="11" rx="2" fill="{color}"/>')
        out.append(f'<text x="{lx + 16}" y="80" font-size="12" fill="#212126">{escape(label)}</text>')
        lx += 135

    y = 96
    out.append(f'<rect x="20" y="{y}" width="{width - 40}" height="{hist_h - 12}" rx="9" fill="#FFFAF1" stroke="#E3E3E7"/>')
    out.append(f'<text x="36" y="{y + 24}" font-size="14" font-weight="600" fill="#212126">Aggregate syscall duration histogram</text>')
    ry = y + 40
    for item in series:
        total = max(1, sum(item["hist"]))
        out.append(f'<text x="36" y="{ry + 14}" font-size="12" fill="#212126">{escape(item["name"][:34])}</text>')
        bx, bw = 270.0, 520.0
        out.append(f'<rect x="{bx}" y="{ry + 2}" width="{bw}" height="16" rx="3" fill="#EDEDF1"/>')
        cx = bx
        for count, color in zip(item["hist"], COLORS):
            if count:
                seg = bw * count / total
                out.append(f'<rect x="{cx:.2f}" y="{ry + 2}" width="{max(1.0, seg):.2f}" height="16" fill="{color}"/>')
                cx += seg
        out.append(f'<text x="{bx + bw + 12}" y="{ry + 14}" font-size="12" fill="#61616D">'
                   f'{item["calls"]:,} calls · {item["errors"]:,} err</text>')
        ry += 32

    py = y + hist_h
    for item in series:
        rows = item["rows"]
        rates = [r["syscall_count"] * 1e9 / r.get("elapsed_ns", 1e9) for r in rows]
        cpus = [r.get("cpu_percent") or 0.0 for r in rows]
        tail_pct = [100.0 * sum(r["syscall_duration_histogram"][3:]) / max(1, r["syscall_count"]) for r in rows]
        out.append(f'<rect x="20" y="{py}" width="{width - 40}" height="116" rx="9" fill="#FFFAF1" stroke="#E3E3E7"/>')
        out.append(f'<text x="36" y="{py + 22}" font-size="13" font-weight="600" fill="#212126">'
                   f'{escape(item["name"])} ({len(rows)} intervals)</text>')
        metrics = [
            ("Syscalls/s", rates, "#2866A1", f"peak {max(rates):,.0f}/s"),
            ("CPU %", cpus, "#147456", f"peak {max(cpus):.1f}%" if any(cpus) else "baseline (n/a)"),
            ("Calls ≥1 ms %", tail_pct, "#C91E37", f"peak {max(tail_pct):.1f}%"),
        ]
        for idx, (m_name, vals, color, note) in enumerate(metrics):
            mx = 36 + idx * 300
            out.append(f'<text x="{mx}" y="{py + 42}" font-size="11" fill="#61616D">{escape(m_name)} · {escape(note)}</text>')
            out.append(f'<rect x="{mx}" y="{py + 48}" width="272" height="54" rx="4" fill="#F6F2EA"/>')
            out.append(spark_polyline(vals, mx + 6, py + 53, 260, 44, color))
        py += 128

    out.append("</svg>\n")
    return "".join(out)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="*", type=Path, help="JSON/JSONL result files (defaults to results/*.json)")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output SVG path")
    parser.add_argument("--title", default="eBPF Latency Observer — Capture Summary")
    args = parser.parse_args(argv)
    files = args.files or sorted((Path(__file__).resolve().parents[1] / "results").glob("*.json"))
    series = load_files(files)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(render_svg(series, args.title))
    print(f"Wrote {args.output} ({len(series)} series)", flush=True)


if __name__ == "__main__":
    main(sys.argv[1:])
