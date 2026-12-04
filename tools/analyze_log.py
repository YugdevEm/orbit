#!/usr/bin/env python3
"""Summarise an Orbit notification capture session.

Usage:
    python3 tools/analyze_log.py <session-folder> [--out report.md]

The session folder is the one under
Android/data/com.yugdev.orbit/files/sessions/<id>/ and contains
meta.json, notifications.ndjson and icons/.
"""

import argparse
import json
import statistics
from collections import defaultdict
from pathlib import Path


def read_jsonl(path):
    records = []
    bad = 0
    with path.open(encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            try:
                records.append(json.loads(line))
            except json.JSONDecodeError:
                bad += 1
    return records, bad


def icon_hash(record):
    for field in ("smallIcon", "largeIcon"):
        icon = record.get(field)
        if isinstance(icon, dict) and icon.get("hash"):
            return icon["hash"], field
    return "-", None


def sample(values, limit=3):
    seen = []
    for value in values:
        if value and value not in seen:
            seen.append(value)
        if len(seen) >= limit:
            break
    return " | ".join(seen)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session", type=Path, help="session folder or notifications.ndjson")
    parser.add_argument("--out", type=Path, help="write Markdown here instead of stdout")
    args = parser.parse_args()

    root = args.session
    ndjson = root / "notifications.ndjson" if root.is_dir() else root
    if not ndjson.exists():
        raise SystemExit(f"no log at {ndjson}")

    records, bad = read_jsonl(ndjson)
    events = [r for r in records if r.get("type") == "event"]
    notes = [r for r in records if r.get("type") == "notification"]
    removals = [r for r in records if r.get("type") == "removed"]
    dump_errors = [r for r in records if r.get("type") == "dump_error"]

    lines = [f"# Orbit capture report — {ndjson.parent.name}", ""]

    meta_path = ndjson.parent / "meta.json"
    if meta_path.exists():
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
        lines += ["## Device", ""]
        for key in (
            "model",
            "manufacturer",
            "androidRelease",
            "sdk",
            "locale",
            "mapsVersion",
            "appVersion",
            "captureAll",
            "batteryOptimized",
        ):
            if key in meta:
                lines.append(f"- **{key}**: {meta[key]}")
        lines.append("")

    lines += [
        "## Volume",
        "",
        f"- notifications: {len(notes)}",
        f"- removals: {len(removals)}",
        f"- events: {len(events)}",
        f"- dump errors: {len(dump_errors)}",
        f"- unparseable lines: {bad}",
    ]

    if notes:
        times = [r.get("postTime") or r.get("ts") for r in notes]
        times = [t for t in times if isinstance(t, (int, float))]
        if len(times) > 1:
            deltas = [b - a for a, b in zip(times, times[1:]) if b >= a]
            if deltas:
                lines.append(f"- median gap: {statistics.median(deltas) / 1000:.2f} s")
                lines.append(f"- max gap: {max(deltas) / 1000:.2f} s")
    lines.append("")

    lines += ["## Field coverage", ""]
    for field in ("title", "text", "subText", "bigText", "infoText", "summaryText", "ticker"):
        count = sum(1 for r in notes if r.get(field))
        lines.append(f"- `{field}`: {count}/{len(notes)}")

    remote = sum(
        1
        for r in notes
        if isinstance(r.get("remoteViews"), dict)
        and any(
            isinstance(v, dict) and v.get("text")
            for v in r["remoteViews"].values()
        )
    )
    lines.append(f"- RemoteViews text: {remote}/{len(notes)}")
    lines.append("")

    groups = defaultdict(list)
    for record in notes:
        key, field = icon_hash(record)
        groups[(key, field)].append(record)

    lines += ["## Icons", ""]
    for (key, field), group in sorted(groups.items(), key=lambda item: -len(item[1])):
        files = sorted(
            {
                r[field]["file"]
                for r in group
                if isinstance(r.get(field), dict) and r[field].get("file")
            }
        )
        lines.append(f"### `{key}` ({field or 'none'}, {len(group)} posts)")
        lines.append("")
        lines.append(f"- files: {', '.join(files) if files else '—'}")
        lines.append(f"- titles: {sample([r.get('title') for r in group]) or '—'}")
        lines.append(f"- text: {sample([r.get('text') for r in group]) or '—'}")
        lines.append(f"- subText: {sample([r.get('subText') for r in group]) or '—'}")
        lines.append("")

    report = "\n".join(lines).rstrip() + "\n"
    if args.out:
        args.out.write_text(report, encoding="utf-8")
        print(f"wrote {args.out}")
    else:
        print(report)


if __name__ == "__main__":
    main()
