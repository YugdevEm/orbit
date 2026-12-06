# Ride analysis — 2026-12-05

Session `20261205-133517`, OnePlus CPH2723, Google Maps `26.49.00.1032234246`,
en-GB, ~33 minutes (13:35–14:08), `captureAll=true`, battery optimisation off.

## Verdict

The notification stream contains everything a circular turn-by-turn display
needs — maneuver, distance, ETA, road, and maneuver icon — and it is captured
with the screen off. The one real defect is **timeliness**, not content:
notification callbacks were delivered in bursts up to ~6 minutes late while the
phone slept. Content is sufficient; delivery needs the wake lock that was added
to `RecordingService`.

## Volume

| metric | value |
|---|---|
| notifications | 1960 |
| navigation posts (`category=navigation`) | 1146 |
| dump errors | 0 |
| unparseable lines | 0 |
| captured with screen off | 1079 / 1146 |
| distinct maneuver icons | 5 + "none" |

## What the navigation notification provides

Fields on the nav notification (`id=1`, `channel=1_foreground_1`,
`group=navigation_status_notification_group`):

- `title` — `"<distance> · <instruction>"`, e.g. `290 m · Turn right`,
  `4.8 km · Turn left onto One Way`, `Head towards Aleeswaram Rd`.
  Present on 1146/1146 posts.
- `subText` — ETA clock, e.g. `Arrive 2:06 pm`. Present on 1140/1146.
- `largeIcon` — the maneuver arrow bitmap (77×77), plus `smallIcon` (128×128).
- `actions` — "Exit navigation".
- `progress` / `progressMax` / `progressPoints` / `progressSegments` — route
  progress; `progressPoints` was empty, not needed.
- `category=navigation` — a clean filter that excludes the 804 unrelated Maps
  `Aggregate_AlertingSection` posts.
- State titles: `Rerouting...` (1), `Arriving` / `Arriving at <dest>` (6).

Distance prefixes appear on 960/1146 posts; the remaining 186 are bare
instructions shown at/past the turn (`Turn right`, `Turn left onto SH50`).

### Maneuver icons seen

| pixels | posts | instruction |
|---|---|---|
| right arrow | 504 | Turn right |
| left arrow | 268 | Turn left onto One Way (4.9 km) |
| straight arrow | 184 | Turn left onto One Way (9.6 km) |
| destination flag | 162 | `<dist> · B Cinemas, Anjoor` |
| straight arrow | 21 | Head towards Aleeswaram Rd |
| none | 7 | Rerouting…, Arriving |

`fb260d…` and `e29492…` are different PNG encodings of the **same straight
arrow** (identical pixels), so there are five visually distinct icons.

Note: during the long 9.6 km leg the icon was straight while the text said
"Turn left". Render the icon as-is (that is what Maps shows) and treat `title`
as the semantic label — do **not** assume the icon always equals the next turn.

8×8 dHash separates the distinct arrows on this set. A 16×16 binary
luminance/alpha signature gives more margin (≥25 % pairwise distance) and is
the safer fingerprint if Maps changes icon artwork. "Same pixels, different
file" also means sha256 dedupe kept two files for one arrow.

## The problem: delivery latency

The notification's own `postTime` versus the time the listener logged it:

| metric | value |
|---|---|
| median lag | 24.3 s |
| p95 lag | 170.2 s |
| max lag | 350.3 s (~5.8 min) |
| delivered >5 s late | 933 / 1146 |
| delivered >30 s late | 501 / 1146 |

The app logs each delivery, so no posts were lost; they arrived in bursts when
the process woke. This is CPU suspend under screen-off, not Maps throttling.
The wake lock added to `RecordingService` is intended to fix it and still needs
a ride to confirm.

## Gaps to close

1. **Real-time delivery** — verify the wake lock; also whitelist Orbit in
   OnePlus/ColorOS auto-launch and "don't freeze" settings.
2. **Maneuvers not exercised** — roundabout, U-turn, keep/slight left-right,
   merge, motorway exit. One more ride with a roundabout is needed.
3. **No "then" / second instruction** — only the current maneuver is exposed.
4. **No GPS/speed/heading** — not in notifications; not needed for step 1.
5. **Locale** — instructions are English and en-GB metric (`m`/`km`,
   `Arrive 2:06 pm`). A parser must be locale-aware for other users.
6. **Noise** — this ride ran with the old capture-all toggle on; it has since
   been removed. Capture is now Maps/Maps Go only.
7. **ETA is a clock string** — parse to minutes-remaining on the phone before
   sending to the display.

## Suggested payload to the firmware

```
state:      idle | navigating | rerouting | arriving
arrow:      left | right | straight | uturn | roundabout | merge | arrive
distanceM:  int            (0 when none)
instruction: string        (short, from title after "·")
etaMinutes: int            (parsed from subText)
updatedAt:  epoch ms
```

Classification belongs on the Android side: parse `title` for the maneuver and
distance, and/or match the icon against a 16×16 template set. Send an enum, not
the raw PNG.
