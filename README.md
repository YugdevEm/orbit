# Orbit

A handlebar-mounted circular navigation display for a motorcycle, driven by a
phone app over BLE. The device is an ESP32-S3 SuperMini with a GC9A01 round
LCD; the phone is an Android companion app.

The name comes from the ring-shaped screen and the waypoint ("orbit") model.

## Repository layout

```
android/    Android companion app (Kotlin)
firmware/   ESP32-S3 firmware (PlatformIO + Arduino)
docs/       Hardware wiring, circuit diagrams and the BLE contract
tools/      Log analyzer
```

## Current step

**Step 1 (logger) is done and proven.** Two screen-off rides showed the ColorOS
freezer was delaying notifications by minutes; the silent-audio `mediaPlayback`
foreground service fixed it (median delivery lag 0.13 s, zero heartbeat gaps
>10 s on the post-fix ride).

**Steps 2-5 (BLE link + render) are implemented.** The app scans for the ESP32
by service UUID, connects as a GATT client, classifies the maneuver on the
phone, and writes NAV, APP, CALL, TIME and ROAD frames. Firmware `0.2.3` advertises,
logs every frame over serial, and renders the GC9A01: maneuver glyphs,
status/app screens, call overlay, 12-hour local clock, battery badge and ring
gauge, and the full-screen charging animation with ring sparkles. Short,
double and long button presses are handled, including deep sleep/wake.

Bench hardware status:

- Battery sense on GPIO 2 (10 kΩ/10 kΩ divider + 100 nF cap): verified and
  stable (e.g. `4.00 V 80%`, pin spread 0–2 mV, including with USB plugged).
- USB-present sense on GPIO 4 (4.7 kΩ/7.5 kΩ divider): still pending. Tap the
  charger/module Type-C VBUS, **not** the board `5V` pin once a boost supplies
  it (~5 V on battery would always report charging). Wire
  `charger VBUS → 4.7 kΩ → GPIO 4 → 7.5 kΩ → GND` and 100 nF at GPIO 4.
- Physical button is on GPIO 5. There is no panel power latch yet: deep sleep
  drops the ESP32 but leaves the backlight supply powered.
- **Battery boot issue:** at a ~3.6 V cell the board only shows backlight or
  freezes on the ORBIT splash. The SuperMini has no boost converter; on battery
  the `5V` rail is Vcell − BAT60B drop (~0.3 V), so the ME6217C33 LDO is in
  dropout and display/BLE current spikes brown the ESP32 out. Firmware `0.2.1`
  is configured for the boosted 5 V path (3.2 V shutdown, 3.2–4.2 V gauge).
  On the stock BAT60B path set `ORBIT_LOW_BATTERY_MV=3700` and use a 3.7–4.2 V
  gauge curve; the boost-plus-Schottky fix (MT3608/SX1308 or the IP5306
  power-bank module) is detailed in [docs/hardware-wiring.md](docs/hardware-wiring.md),
  the full circuit diagram [docs/orbit-circuit-diagram.svg](docs/orbit-circuit-diagram.svg),
  the stock schematic [docs/orbit-schematic.svg](docs/orbit-schematic.svg), and
  the module wiring [docs/orbit-ip5306-wiring.svg](docs/orbit-ip5306-wiring.svg).

Next: wire and verify the GPIO 4 USB-sense divider, ride-test the mounted
display and real calls, confirm the SuperMini charge current for the 500 mAh
cell, then step 8 bonding/pairing. The circuit diagram, connection tables and
low-battery notes are in [docs/hardware-wiring.md](docs/hardware-wiring.md);
the 12-hour clock, troubleshooting and the serial commands (`s`, `p`, `g`, …)
are in [firmware/README.md](firmware/README.md).

The logger still captures Google Maps navigation notifications and writes a
replayable record of what the phone actually provides: title, text, subtext,
all extras, actions, small and large icons, and a best-effort dump of custom
RemoteViews. Icons are saved as PNGs and hashed so that maneuver glyphs can be
clustered into a stable enum later.

## Build

```bash
cd android
./gradlew :app:assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Toolchain: Gradle 8.13, AGP 8.13.0, Kotlin 2.0.21, JDK 17, minSdk 28,
compile/target SDK 36.

Unit tests for the maneuver classifier and the wire frame:

```bash
cd android
./gradlew :app:testDebugUnitTest
```

## Build the firmware

```bash
pipx install platformio
cd firmware
pio run -t upload
pio device monitor
```

See [firmware/README.md](firmware/README.md) for the nRF Connect test, the
serial output, and the GC9A01 wiring.

## Display link

1. Flash the firmware and open the serial monitor.
2. In Orbit, tap **Find display**. Grant the Bluetooth permission if asked.
3. Pick `Orbit-XXXX` from the dialog. The status card shows *Connected to …*
   and the firmware version.
4. Start recording. Navigation posts are classified on the phone and written to
   the display in real time; the service sends a heartbeat every 5 s.

The link is independent of recording: a disconnected display never stops the
logger, and the phone reconnects with backoff when the display returns. The
contract (UUIDs, 13-byte NAV frame, maneuver enum, STATUS) is in
[docs/ble-protocol.md](docs/ble-protocol.md).

## Capturing a session

1. Install the app and grant notification access.
   On Android 13+ sideloads, first allow restricted settings from
   App info -> menu -> Allow restricted settings.
2. Allow background (disable battery optimisation) for Orbit.
3. Open Orbit, tap **Start recording**. Leave **Keep-alive audio (silent)** on
   and apply the OnePlus settings in [Keep-alive on aggressive
   OEMs](#keep-alive-on-aggressive-oems).
4. Start navigation in Google Maps in two-wheeler mode, lock the screen, and
   ride the test route.
5. Stop recording, then **Share log**.

Sessions live under
`Android/data/com.yugdev.orbit/files/sessions/<session>/`:

```
meta.json              device, Android/Maps versions, locale, start time
notifications.ndjson   one JSON record per notification post/removal, plus
                       `heartbeat` and `screen_on`/`screen_off` events
icons/                 one PNG per distinct icon
```

The exported zip contains the whole session folder.

To turn a session into a report:

```bash
python3 tools/analyze_log.py path/to/session --out report.md
```

It groups posts by icon hash, lists the sample titles and text for each group,
and reports field coverage, update cadence, delivery lag, and heartbeat gaps —
the inputs to the maneuver enum and the BLE payload design.

## Keep-alive on aggressive OEMs

The logger holds a partial wake lock and runs a foreground service. On
ColorOS/OxygenOS that is not always enough: the OEM freezer can suspend the
process while the screen is off, releasing the wake lock and delaying
notification callbacks by minutes.

To defend against that, the service also plays a looping silent WAV at volume 0
and declares the `mediaPlayback` foreground-service type. The
**Keep-alive audio (silent)** switch in the app controls it; leave it on for
rides. If it interferes with other media, turn it off and rely on the settings
below.

On OnePlus, also set:

- Battery → App optimisation → Orbit → **Don't optimise**
- **Allow background activity**
- **Auto-launch**
- Battery → **Sleep standby optimisation** → off
- Lock Orbit in the recents screen

Every session writes a `heartbeat` event every 5 s. A gap in the heartbeat is a
window where the OS suspended the app, so the analyzer can report freeze time
directly.

## Test route

A short loop with known, ordered maneuvers: left, right, straight-through,
roundabout (2nd and 3rd exit), U-turn, arrival, plus one deliberate reroute.
Two-wheeler mode, screen off, phone pocketed, battery saver off.
