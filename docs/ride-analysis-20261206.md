# Ride analysis — 2026-12-06

Session `20261206-131049`, OnePlus CPH2723, Google Maps `26.49.00.1032234246`,
en-GB, navigation 13:11:18–14:08:53 (~58 min), screen off for almost the whole
ride. Battery optimisation off, app Doze bucket `EXEMPTED` (5). Build `0.1.0 (1)`,
Maps/Maps-Go-only filter, partial wake lock in `RecordingService`.

## Verdict

**Content: complete. Timing: broken.**

This ride closes every content gap from 2026-12-05 — roundabouts, a U-turn,
slight-left and continue-straight are all captured, with zero dump errors. The
notification payload is now proven sufficient for the circular display.

But real-time delivery regressed: the listener was starved for 28 long stretches
and drained ~100 queued notifications at a time. Of the ~58-minute navigation,
the listener was effectively suspended for ~53 minutes. A live turn-by-turn
display cannot be built on this until the OS stops suspending the app.

> **Fix applied 2026-12-06:** the service now plays looping silent audio under a
> `mediaPlayback` foreground-service type and writes a 5 s heartbeat. A live
> screen-off test held the wake lock continuously with no heartbeat gap >5 s.
> See [keepalive-test-20261206.md](keepalive-test-20261206.md). This ride remains
> the pre-fix reference set; the next ride measures the fix. Result:
> [ride-analysis-20261206-1809.md](ride-analysis-20261206-1809.md) — median lag
> 0.13 s, zero freezes.

## Volume

| metric | value |
|---|---|
| notifications | 2256 |
| navigation posts (`category=navigation`) | 2105 |
| dump errors | 0 |
| unparseable lines | 0 |
| captured with screen off | 1802 / 2105 |
| distinct maneuver icons (`largeIcon`) | 9 visually distinct (10 PNGs) + none |
| distinct `smallIcon` PNGs | 23 |

## Maneuver coverage — the 2026-12-05 gap is closed

| instruction | posts | captured before? |
|---|---|---|
| Turn left | 1020 | yes |
| Turn right | 707 | yes |
| Slight left | 117 | **new** |
| Continue straight | 97 | **new** |
| Roundabout (1st / 2nd exit / exit) | 93 | **new** |
| U-turn | 17 | **new** |
| Head / start | 13 | yes |
| Destination label (e.g. `Punkunnam`) | 28 | yes |
| Rerouting | 6 | yes |
| Arriving | 6 | yes |
| `Starting navigation…` | 1 | yes |

Roundabout icons are distinct per exit: `At the roundabout, take the 2nd exit…`
(42), `…take the 1st exit…` (34), `Exit the roundabout…` (17). The U-turn is
`Make a U-turn at Team USA Rd` (17). These are exactly the cases the firmware
classification needs.

A further **97 non-navigation Maps alerts** (lane-closure-style, `category` empty)
are also in the log; they are outside the nav stream and should be ignored by
the display.

The icon/text lesson from 2026-12-05 repeats: the `fb260d…` PNG is a straight
arrow used for both 29 `Turn right to stay…` and 97 `Continue straight…` posts.
Render the icon as-is, but classify the maneuver from `title`.

Field coverage is unchanged and good: `title` 2105/2105, `subText` (ETA)
2098/2105, `largeIcon` 2092/2105. `text`/`bigText`/`infoText`/`summaryText`/
`ticker`/RemoteViews text remain empty, as before.

## The problem: the app is suspended while the screen is off

`postTime` (when Maps posted) vs `ts` (when the listener logged it):

| metric | 2026-12-05 | 2026-12-06 |
|---|---|---|
| median lag | 24.3 s | **41.2 s** |
| p95 lag | 170.2 s | **206.2 s** |
| max lag | 350.3 s | **411.1 s** |
| delivered < 2 s | — | 134 / 2105 (6 %) |
| delivered < 30 s | — | 812 / 2105 (39 %) |
| delivered < 60 s | — | 1358 / 2105 (65 %) |

The posts were not lost — every one was logged — but they arrived in bursts:

- 28 episodes where the log went silent for > 15 s, totalling ~3200 s.
- Worst episode: **102 posts spanning 414 s delivered at 13:29:24** — 6½ minutes
  of navigation flushed at once.
- Screen-off lag (median 43.3 s) is worse than screen-on (33.7 s), as expected.

### Why the wake lock did not help

The process was alive and foreground the whole time:

- `dumpsys batterystats` shows `+fg=u0a344` at 13:10:49 and `-fg` at 14:49:36 —
  continuous foreground, no demotion to cached.
- `dumpsys activity exit-info` shows **no process kill during the ride** (the
  only `o-kill(4010)` entries are before 13:01).
- The app is Doze-exempt (`am get-standby-bucket` = 5 / `EXEMPTED`) and
  `RUN_ANY_IN_BACKGROUND` / `WAKE_LOCK` app-ops are `allow`.

Yet `batterystats` attributes only **~4 minutes** of `Orbit:recording` hold time
to the whole 99-minute recording (27 acquisitions, max 28.2 s), with
`+wake_lock` / `+longwake` events only at 13:33:30, 13:55–13:57 and 14:10. In
other words the lock was **not** held across the screen-off ride.

The most consistent explanation is that ColorOS's freezer (`OplusHansManager` /
`NativeFreezeManager`) is suspending the process and the system releases its
wake lock. A `PARTIAL_WAKE_LOCK` keeps the CPU from suspending; it does **not**
stop the OEM's cgroup freezer from freezing the process, and a frozen process
cannot hold or re-acquire the lock. This is an OEM power-management behaviour,
not a Maps or parsing problem. A heartbeat will confirm it directly next ride.

## What this means for step 2

- The capture format, filtering, icon handling and maneuver vocabulary are
  ready. Offline analysis and firmware classification can proceed on this data.
- A **live** display is blocked. Median 41 s / p95 206 s is unusable for
  turn-by-turn; the rider would see stale instructions.
- The fix is on the keep-alive side, not the capture side.

## Recommended next steps

1. **Instrument the freeze.** Append a `heartbeat` event every ~5 s while
   recording. Then a screen-off session shows exactly when the process was
   frozen, without needing to infer it from notification lag.
2. **Defeat the OEM freezer.** In order of reliability on ColorOS:
   - Run a **`mediaPlayback` foreground service with silent audio** — ColorOS
     keeps media apps scheduled; `specialUse` alone does not.
   - Guide the user through OnePlus settings: Battery → App optimisation →
     Orbit → **Don't optimise**, **Allow background activity**, **Auto-launch**;
     Battery → **Sleep standby optimisation = off**; lock Orbit in recents.
   - Re-acquire the wake lock on a periodic `AlarmManager`/`JobScheduler` tick as
     a fallback (cheap, but the freezer can still starve the tick).
3. **Re-test one screen-off ride** and compare median/p95 lag and the heartbeat
   gaps. Success = median lag < 2 s and no gap > 10 s.
4. Keep the current data as the reference set for maneuver classification:
   it now contains left/right, slight-left, roundabout (1st/2nd/exit), U-turn,
   rerouting and arriving.

## Suggested payload to the firmware (unchanged)

```
state:      idle | navigating | rerouting | arriving
arrow:      left | right | straight | slight-left | slight-right | uturn | roundabout | merge | arrive
distanceM:  int            (0 when none)
instruction: string        (short, from title after "·")
etaMinutes: int            (parsed from subText)
updatedAt:  epoch ms
```

Classification stays on Android: parse `title` for maneuver + distance, send an
enum, never the PNG.
