# Keep-alive test — 2026-12-06 15:41

## Why

Ride 2 (`20261206-131049`) showed that content capture was complete but
delivery was not: median post→log lag 41.2 s, p95 206.2 s, max 411.1 s, with 28
separate gaps >15 s totalling ~3200 s. The app was alive and exempt from Doze
the whole ride, yet the partial wake lock was held for only ~4 minutes across 27
short acquisitions. That is the signature of the ColorOS/OxygenOS process
freezer suspending the app while the screen was off, despite a
`specialUse` foreground service.

## What changed

1. **Silent audio keep-alive.** `SilentAudio` generates a 1 s mono 8 kHz WAV of
   zero samples in the cache dir and loops it with `MediaPlayer` at volume 0.
   The service now declares `mediaPlayback` alongside `specialUse`, which is the
   foreground-service type OEM power managers treat as a real media app and
   leave running.
2. **Heartbeat.** The service writes a `heartbeat` event every 5 s with
   `screenOn`, `wakeLock`, `audio`, `battery`, `charging`. A gap is exactly a
   window where the OS suspended the process, so freezes are measurable from the
   log instead of inferred from notification lag.
3. **Wake lock re-acquisition.** Each heartbeat re-acquires the partial wake lock
   if it is no longer held, and `ACTION_SCREEN_OFF` triggers an immediate
   acquisition. Previously the lock could be dropped and never retaken.
4. **`stopWithTask="false"`.** Swiping the app away no longer takes the service
   with it.
5. **UI.** A **Keep-alive audio (silent)** switch (default on) and a hint about
   the OnePlus-specific battery settings.
6. **Analyzer.** `tools/analyze_log.py` reports heartbeat gap median/max, frozen
   episodes >10 s, and how often `screenOn`/`wakeLock`/`audio` were true.

## Test

Live session `20261206-154152` on the OnePlus CPH2723 (Android 17 / sdk 37):

- Started recording from the UI, screen on for ~8 s.
- Screen off for 75 s (`mWakefulness=Dozing`).
- Screen back on, recording stopped from the UI.

Observed:

```
isForeground=true types=0x00000002            # mediaPlayback
PARTIAL_WAKE_LOCK 'Orbit:recording' LONG isFrozen=false
heartbeats: 35   max gap: 5.0 s   gaps >10 s: 0
audio: 35/35 true   wakeLock: 35/35 true
screen_off / screen_on events written
```

Before the change, the wake lock survived seconds at a time; here it was held
`LONG` across the whole screen-off window and every heartbeat landed on its 5 s
boundary.

## Limits

- A 75 s screen-off test cannot prove a 90 minute ride will behave. The next
  real ride is the actual test; the analyzer now reports freeze time directly.
- The silent stream will appear in the media session list on some devices. It is
  inaudible (all-zero samples, volume 0), but it can be switched off.
- If audio playback is ever rejected, the player retries at most every 30 s
  rather than every heartbeat.

## Next ride checklist

- Keep **Keep-alive audio** on.
- OnePlus settings: Battery → App optimisation → Orbit → **Don't optimise**;
  **Allow background activity**; **Auto-launch**; Sleep standby optimisation
  off; lock Orbit in recents.
- After the ride, run `python3 tools/analyze_log.py <session>` and check the
  **Keep-alive** section. Target: max heartbeat gap under ~10 s and near-zero
  frozen time.

Confirmed on a real screen-off ride:
[ride-analysis-20261206-1809.md](ride-analysis-20261206-1809.md) — 185
heartbeats, max gap 5.0 s, median delivery lag 0.13 s.
