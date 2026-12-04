# Orbit

A handlebar-mounted circular navigation display for a motorcycle, driven by a
phone app over BLE. The device is an ESP32-S3 SuperMini with a GC9A01 round
LCD; the phone is an Android companion app.

The name comes from the ring-shaped screen and the waypoint ("orbit") model.

## Repository layout

```
android/    Android companion app (Kotlin)
firmware/   ESP32-S3 firmware (starts at step 3)
```

## Current step

Step 1: the notification logger.

The companion app currently captures Google Maps navigation notifications and
writes a replayable record of what the phone actually provides: title, text,
subtext, all extras, actions, small and large icons, and a best-effort dump of
custom RemoteViews. Icons are saved as PNGs and hashed so that maneuver glyphs
can be clustered into a stable enum later.

The firmware folder is a placeholder until the notification data has been
proven usable.

## Build

```bash
cd android
./gradlew :app:assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Toolchain: Gradle 8.13, AGP 8.13.0, Kotlin 2.0.21, JDK 17, minSdk 28,
compile/target SDK 36.

## Capturing a session

1. Install the app and grant notification access.
   On Android 13+ sideloads, first allow restricted settings from
   App info -> menu -> Allow restricted settings.
2. Allow background (disable battery optimisation) for Orbit.
3. Open Orbit, tap **Start recording**.
4. Start navigation in Google Maps in two-wheeler mode, lock the screen, and
   ride the test route.
5. Stop recording, then **Share log**.

Sessions live under
`Android/data/com.yugdev.orbit/files/sessions/<session>/`:

```
meta.json              device, Android/Maps versions, locale, start time
notifications.ndjson   one JSON record per notification post/removal
icons/                 one PNG per distinct icon
```

The exported zip contains the whole session folder.

To turn a session into a report:

```bash
python3 tools/analyze_log.py path/to/session --out report.md
```

It groups posts by icon hash, lists the sample titles and text for each group,
and reports field coverage and update cadence — the inputs to the maneuver
enum and the BLE payload design.

## Test route

A short loop with known, ordered maneuvers: left, right, straight-through,
roundabout (2nd and 3rd exit), U-turn, arrival, plus one deliberate reroute.
Two-wheeler mode, screen off, phone pocketed, battery saver off.
