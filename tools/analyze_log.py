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
import re
import statistics
from collections import defaultdict
from pathlib import Path

DISTANCE = re.compile(r"^\s*([\d.,]+)\s*(m|km|ft|mi)\b")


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
    heartbeats = [r for r in events if r.get("event") == "heartbeat"]

    lines = [f"# Orbit capture report — {ndjson.parent.name}", ""]

    meta_path = ndjson.parent / "meta.json"
    if meta_path.exists():
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
        if meta.get("session"):
            lines[0] = f"# Orbit capture report — {meta['session']}"
        lines += ["## Device", ""]
        for key in (
            "model",
            "manufacturer",
            "androidRelease",
            "sdk",
            "locale",
            "mapsVersion",
            "appVersion",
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
        f"- heartbeats: {len(heartbeats)}",
        f"- dump errors: {len(dump_errors)}",
        f"- unparseable lines: {bad}",
    ]

    if notes:
        # Spacing on postTime reflects the source app; spacing on ts reflects
        # what this listener actually received (the difference is delivery lag).
        for label, key in (("posted", "postTime"), ("logged", "ts")):
            times = [r.get(key) for r in notes]
            times = [t for t in times if isinstance(t, (int, float))]
            if len(times) > 1:
                deltas = [b - a for a, b in zip(times, times[1:]) if b >= a]
                if deltas:
                    lines.append(
                        f"- {label} gap: median {statistics.median(deltas) / 1000:.2f} s, "
                        f"max {max(deltas) / 1000:.2f} s"
                    )
    lines.append("")

    if heartbeats:
        lines += ["## Keep-alive", ""]
        ordered = sorted(
            (r for r in heartbeats if isinstance(r.get("ts"), (int, float))),
            key=lambda r: r["ts"],
        )
        gaps = [(b["ts"] - a["ts"]) / 1000 for a, b in zip(ordered, ordered[1:])]
        gaps = [g for g in gaps if g >= 0]
        if gaps:
            frozen = [g for g in gaps if g > 10]
            lines.append(
                f"- heartbeat gap: median {statistics.median(gaps):.1f} s, "
                f"max {max(gaps):.1f} s"
            )
            lines.append(
                f"- frozen episodes (>10 s): {len(frozen)}, "
                f"total {sum(frozen):.0f} s"
            )
            if frozen:
                worst = sorted(frozen, reverse=True)[:8]
                lines.append(
                    "- worst gaps: " + ", ".join(f"{g:.0f} s" for g in worst)
                )
        for field in ("screenOn", "wakeLock", "audio"):
            values = [r.get(field) for r in heartbeats if field in r]
            if values:
                true = sum(1 for v in values if v)
                lines.append(f"- heartbeat `{field}`: {true}/{len(values)} true")
        if any("powerSave" in r for r in heartbeats):
            values = [r.get("powerSave") for r in heartbeats]
            true = sum(1 for v in values if v)
            lines.append(f"- heartbeat `powerSave`: {true}/{len(values)} true")
        lines.append("")

    nav = [r for r in notes if r.get("category") == "navigation"]
    if nav:
        lines += ["## Navigation quality", ""]
        lines.append(f"- navigation posts: {len(nav)}/{len(notes)}")
        screen_on = sum(1 for r in nav if r.get("screenOn"))
        lines.append(
            f"- captured with screen off: {len(nav) - screen_on}/{len(nav)}"
        )
        titled = sum(1 for r in nav if r.get("title"))
        eta = sum(1 for r in nav if r.get("subText"))
        dist = sum(1 for r in nav if DISTANCE.match(r.get("title") or ""))
        lines.append(f"- `title` present: {titled}/{len(nav)}")
        lines.append(f"- `subText` (ETA) present: {eta}/{len(nav)}")
        lines.append(f"- title starts with distance: {dist}/{len(nav)}")

        lags = sorted(
            (r.get("ts", 0) - r.get("postTime", 0)) / 1000
            for r in nav
            if isinstance(r.get("postTime"), (int, float))
        )
        lags = [x for x in lags if x >= 0]
        if lags:
            p95 = lags[min(len(lags) - 1, int(len(lags) * 0.95))]
            late = sum(1 for x in lags if x > 5)
            very_late = sum(1 for x in lags if x > 30)
            lines.append(
                f"- delivery lag (post→log): median {statistics.median(lags):.1f} s, "
                f"p95 {p95:.1f} s, max {max(lags):.1f} s"
            )
            lines.append(
                f"- posts delivered >5 s late: {late}/{len(lags)}, "
                f">30 s late: {very_late}/{len(lags)}"
            )

        states = defaultdict(int)
        for r in nav:
            title = r.get("title") or ""
            if "Rerouting" in title:
                states["Rerouting"] += 1
            elif "Arriving" in title:
                states["Arriving"] += 1
        if states:
            lines.append(
                "- non-turn states: "
                + ", ".join(f"{k}={v}" for k, v in sorted(states.items()))
            )

        by_icon = defaultdict(list)
        for r in nav:
            icon = (r.get("largeIcon") or {}).get("sha256") or "none"
            by_icon[icon].append(r)
        lines.append("")
        lines.append("### Maneuver icons (largeIcon)")
        lines.append("")
        for sha, group in sorted(by_icon.items(), key=lambda item: -len(item[1])):
            titles = sample([r.get("title") for r in group], limit=2)
            lines.append(
                f"- `{sha[:12]}` — {len(group)} posts — "
                f"{titles or '—'}"
            )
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
