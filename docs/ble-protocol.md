# Orbit BLE protocol

Contract between the Android app (GATT **central/client**) and the ESP32-S3
display (GATT **peripheral/server**). The phone scans for the service UUID,
connects, and writes a compact navigation state. The display never receives
images or JSON; it renders the maneuver from an enum.

Status: **v1 implemented** in firmware `0.2.7` (advertise, NAV/APP/CALL/TIME/
ROAD write, STATUS notify with measured battery percent and charging bit when
the sense dividers are wired, CMD indicate, serial log, GC9A01 render,
recording/journey screens, call overlay, double-press clock, full-screen
charging animation with flowing ring sparkles, typed status and glyph-morph
animations, boot logo animation) and app `0.3.5` (scan, connect, write, classify, mirrored-icon,
road-name extraction)
U-turn side, active Maps journey tracking, app-state screens, call overlay,
button drop command, TIME sync). Bonding and the `CONFIG` characteristic are
still open.

## 1. Roles and discovery

```
ESP32-S3 (peripheral)                     Phone (central)
advertise service UUID  ───────────────▶  ScanFilter(service UUID)
GATT server             ◀──────────────▶  GATT client
                        ◀───────────────  NAV write (13 bytes)
                        ◀───────────────  APP write (8 bytes)
                        ◀───────────────  TIME write (8 bytes)
                        ◀───────────────  CALL write (20 bytes)
                        ◀───────────────  ROAD write (20 bytes)
                        ───────────────▶  STATUS notify (8 bytes)
                        ───────────────▶  CMD indicate (8 bytes)
```

- The ESP32 advertises; the phone scans and connects. The phone is not
  discoverable and does not need `BLUETOOTH_ADVERTISE`.
- Do **not** discover by device name or by "active connections". Android has no
  public API that lists active BLE connections, and the name is not an identity.
  The service UUID is the identity; the name is only for the picker.
- Device name: `Orbit-XXXX`, where `XXXX` is the last two bytes of the BLE MAC
  in hex. Name goes in the scan response; the service UUID goes in the
  advertising packet.

### UUIDs

Readable project UUIDs, not registered with the Bluetooth SIG:

| Object | UUID |
|---|---|
| Service | `4f524249-5400-4f52-4249-540000000000` |
| `NAV` characteristic | `4f524249-5400-4f52-4249-540000000001` |
| `STATUS` characteristic | `4f524249-5400-4f52-4249-540000000002` |
| `CONFIG` characteristic (reserved) | `4f524249-5400-4f52-4249-540000000003` |
| `CALL` characteristic | `4f524249-5400-4f52-4249-540000000004` |
| `CMD` characteristic | `4f524249-5400-4f52-4249-540000000005` |
| `APP` characteristic | `4f524249-5400-4f52-4249-540000000006` |
| `TIME` characteristic | `4f524249-5400-4f52-4249-540000000007` |
| `ROAD` characteristic | `4f524249-5400-4f52-4249-540000000008` |

### Advertising payload

- Flags: LE General Discoverable, BR/EDR not supported.
- Complete list of 128-bit service UUIDs: the service UUID.
- Manufacturer data (optional but recommended): company ID `0xFFFF` (test),
  4-byte device ID, 1-byte protocol major.
- Scan response: complete local name `Orbit-XXXX`.
- Advertising interval 100–200 ms while disconnected; stop advertising while
  connected and restart on disconnect.

## 2. GATT table

| Characteristic | Direction | Properties | Security | Payload |
|---|---|---|---|---|
| `NAV` | phone → display | Write | Encrypted (bonded) | 13 bytes |
| `STATUS` | display → phone | Read, Notify | Encrypted (bonded) | 8 bytes |
| `CONFIG` | phone → display | Write | Encrypted (bonded) | reserved for v2 |
| `CALL` | phone → display | Write | Encrypted (bonded) | 20 bytes |
| `CMD` | display → phone | Indicate | Encrypted (bonded) | 8 bytes |
| `APP` | phone → display | Write | Encrypted (bonded) | 8 bytes |
| `TIME` | phone → display | Write | Encrypted (bonded) | 8 bytes |
| `ROAD` | phone → display | Write | Encrypted (bonded) | 20 bytes |

`NAV` uses **Write With Response** in v1. At Maps' ~0.5–1 Hz update rate the
extra round trip is irrelevant, and `onCharacteristicWrite` gives a per-frame
ACK. `Write Without Response` can be added later with a sequence-based
fallback.

`APP`, `TIME`, `CALL`, and `ROAD` also use **Write With Response** and are
written only on a state change or sync tick. They share the single outstanding-
write queue with `NAV`; `APP` is sent before a pending `NAV` frame so the
display applies the new app state before new navigation data, and `TIME` is
sent after `APP` before pending navigation. `CMD` uses **Indicate** so the
phone's GATT stack acknowledges the button command; it is only armed once the
phone subscribes to its CCCD.

The 13-byte `NAV`, 8-byte `APP`, 8-byte `TIME`, 20-byte `CALL`, and 20-byte
`ROAD` frames fit the default 20-byte ATT payload, so the link works without
MTU negotiation. v1 does not request a larger MTU.

## 3. NAV frame (13 bytes, little-endian)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | magic | `0x4F` (`'O'`) |
| 1 | 1 | version | `0x01` |
| 2 | 1 | type | `0x01` state, `0x02` heartbeat, `0x03` idle |
| 3 | 1 | maneuver | enum below |
| 4 | 1 | flags | bit0 navigating, bit1 stale, bit2 demo, bits 3–7 reserved |
| 5 | 2 | distance_m | uint16 LE, `0xFFFF` = unknown |
| 7 | 2 | eta_min | uint16 LE, `0xFFFF` = unknown |
| 9 | 4 | seq | uint32 LE, increments per frame, wraps |

Rules:

- **State** (`0x01`) is written when the maneuver, distance or ETA changes, and
  on every Maps post.
- **Heartbeat** (`0x02`) repeats the current state every 5 s while a journey is
  active, even if Maps has not posted an update for a while. The display uses it
  as a liveness signal so an ongoing quiet journey does not turn amber.
- **Idle** (`0x03`) clears the stored navigation state when navigation ends or
  recording stops. With `APP` known the display then shows the matching status
  screen; without `APP` it falls back to the legacy waiting screen.
- The phone keeps a single pending frame. If a write is in flight, the newer
  state replaces the pending one; intermediate frames are dropped. Only the
  latest state matters.
- `distance_m` saturates at 65534. `eta_min` is computed on the phone from the
  notification's `subText` (e.g. `Arrive 6:24 pm`), not sent as a clock time.
- If the title has no distance (e.g. `Head east`), send `0xFFFF`.
- The maneuver is classified from `title`. The large icon is consulted only
  for a U-turn, where Maps omits the side from the text and mirrors the glyph
  instead. The phone reads that mirror and sends `0x17`/`0x18`; if the glyph is
  missing or symmetric it sends generic `0x08` and the display applies its
  traffic-side default. Other maneuvers never use the icon: the same straight
  arrow is used for `Continue straight` and `Turn right to stay…`.

### Maneuver enum

| Value | Meaning | Value | Meaning |
|---|---|---|---|
| `0x00` | none / idle | `0x0C` | roundabout, other exit |
| `0x01` | straight | `0x0D` | merge |
| `0x02` | left | `0x0E` | fork left |
| `0x03` | right | `0x0F` | fork right |
| `0x04` | slight left | `0x10` | highway entrance |
| `0x05` | slight right | `0x11` | highway exit |
| `0x06` | sharp left | `0x12` | arrive |
| `0x07` | sharp right | `0x13` | rerouting |
| `0x08` | U-turn | `0x14` | off-route |
| `0x09` | roundabout, 1st exit | `0x15` | start navigation |
| `0x0A` | roundabout, 2nd exit | `0x16` | destination label |
| `0x0B` | roundabout, 3rd exit | `0x17` | U-turn left |
| | | `0x18` | U-turn right |
| `0x19–0xFF` | reserved | | |

## 4. APP frame (8 bytes, little-endian)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | magic | `0x4F` (`'O'`) |
| 1 | 1 | version | `0x01` |
| 2 | 1 | flags | bit0 recording on, bit1 active Maps journey, bits 2–7 reserved |
| 3 | 1 | reserved | `0x00` |
| 4 | 4 | seq | uint32 LE, increments per frame, wraps |

Rules:

- `recording` reflects whether the Orbit app has a recording session active.
  `journey` is true while the notification centre holds at least one ongoing
  Google Maps navigation notification (`com.google.android.apps.maps` or
  `com.google.android.apps.mapslite`, category `navigation`, `isOngoing`).
- The phone tracks the notification centre continuously through the existing
  `NotificationListenerService`: it syncs `activeNotifications` when the
  listener connects, when recording starts, and on every recording heartbeat
  to reconcile missed OEM callbacks; it also updates on every Maps notification
  post/removal. Removing the ongoing navigation notification is the explicit
  signal that the user cancelled or finished the journey; silence alone is
  not.
- The phone writes `APP` on connect, when recording starts/stops, and whenever
  the active Maps notification set changes. It is re-sent after reconnect.
- While recording is off the display shows `START RECORDING / IN ORBIT APP`.
  While recording is on but no Maps journey is active it shows
  `START JOURNEY / IN GOOGLE MAPS`. While a journey is active it keeps showing
  the latest accepted `NAV` frame even when Maps stops posting updates; if no
  `NAV` frame has arrived yet it shows `JOURNEY ACTIVE / WAITING FOR MAPS`.
- Turning recording or journey off clears the stored `NAV` state so an old
  maneuver can never leak into the next journey. Apps/older firmware without
  `APP` simply never receive it and keep the legacy `NAV`-only behaviour.
- While recording and journey are both active the phone continues repeating
  the latest `NAV` state every 5 s as a heartbeat (no 60 s freshness cutoff),
  so a quiet but ongoing journey keeps showing the last navigation frame.

## 5. TIME frame (8 bytes, little-endian)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | magic | `0x4F` (`'O'`) |
| 1 | 1 | version | `0x01` |
| 2 | 4 | epoch_s | uint32 LE, UTC seconds since Unix epoch |
| 6 | 2 | tz_offset_min | int16 LE, phone local offset from UTC in minutes |

Rules:

- The phone writes `TIME` on connect and every 5 minutes while connected, so
  DST/timezone changes and clock drift are corrected without user action.
- The display converts the snapshot to local seconds and ticks it locally with
  its own monotonic clock. The clock keeps running while the phone is quiet or
  disconnected; a power cycle/deep sleep clears it until the next sync.
- `TIME` is independent of recording/journey state and never clears `NAV`.
  Older firmware lacks the characteristic and ignores it; older app versions
  do not send it, so the clock screen shows `NO TIME SYNC`.
- A double press of the physical button toggles the clock screen over the
  current maps/status screen. A call overlay still takes precedence while
  ringing/active.

## 6. CALL frame (20 bytes, little-endian)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | magic | `0x4F` (`'O'`) |
| 1 | 1 | version | `0x01` |
| 2 | 1 | type | `0x01` ringing, `0x02` active, `0x03` ended |
| 3 | 1 | label length | `0..16` bytes |
| 4 | 16 | caller label | UTF-8, zero-padded, may be empty |

Rules:

- The phone sends `ringing` when telephony reports `CALL_STATE_RINGING`, `active`
  when it reports `CALL_STATE_OFFHOOK`, and `ended` on return to
  `CALL_STATE_IDLE`. Telephony is authoritative; the dialer notification is only
  the source of the caller label.
- The caller label is the dialer call notification's contact title, or its text
  when the title is generic. It is truncated to 16 UTF-8 bytes on a character
  boundary. When no label is known the length is `0` and the display shows a
  generic placeholder.
- `CALL` writes share the single outstanding-write rule with `NAV`. If a call
  update arrives while a write is in flight, the latest update wins.
- While `ringing`/`active` the display replaces whatever screen is active with
  the call screen. On `ended` (or disconnect) it immediately restores the
  screen implied by the latest `APP`/`NAV` state: navigation, a status screen,
  or idle if no state has been received.
- The phone re-sends the latest active call after reconnect. Older firmware
  without `CALL` never receives the update; the phone keeps sending `NAV`.

## 7. ROAD frame (20 bytes, little-endian)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | magic | `0x4F` (`'O'`) |
| 1 | 1 | version | `0x01` |
| 2 | 1 | label length | `0..17` bytes |
| 3 | 17 | road name | UTF-8, zero-padded, may be empty |

Rules:

- The road name is the destination of the current instruction, extracted from
  the Maps title where present, e.g. `Turn left onto MG Road` → `MG Road`,
  `Turn right on Karikath Lane` → `Karikath Lane`. Send only the road name, not
  the full instruction. Truncate to 17 UTF-8 bytes on a character boundary.
- Write `ROAD` when the road name changes, when a new journey starts, and with
  an empty label when navigation ends or the current instruction has no road
  name. Re-send the latest road after reconnect.
- The firmware displays `ONTO <ROAD NAME>` as a small dim 1× line below the
  distance only for turn-like maneuvers (left/right/slight/sharp, U-turn,
  roundabouts, merge, keep/fork, ramp/exit). It is hidden for straight
  stretches, arrival, rerouting, off-route, destination, and status screens.
  The display uppercases ASCII, truncates long names with `..`, and caps the
  line at 17 characters so it stays inside the round bezel.
- `ROAD` is independent of `NAV`: a road update never clears the maneuver or
  distance, and older firmware without `ROAD` simply ignores the write.

## 8. CMD frame (8 bytes, little-endian)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | magic | `0x4F` (`'O'`) |
| 1 | 1 | version | `0x01` |
| 2 | 1 | command | `0x01` drop/reject current call |
| 3 | 1 | reserved | `0x00` |
| 4 | 4 | seq | uint32 LE, increments per command |

Rules:

- The display sends `drop` only when the call overlay is active and the physical
  button receives a short press. A short press with no active call is ignored.
- The characteristic supports **Indicate**; the display checks that the phone
  subscribed before sending and logs the indicate status.
- The phone deduplicates by `seq` for the lifetime of the connection and calls
  `TelecomManager.endCall()` with the runtime `ANSWER_PHONE_CALLS` permission.
  `endCall()` rejects a ringing call or ends the foreground active call. On
  API 36 it is deprecated but remains the only non-default-dialer API; if an OEM
  blocks it, the fallback is becoming the default dialer and implementing
  `InCallService`.
- Older phones/apps without `CMD` never subscribe; the firmware simply reports
  that the phone has not enabled CMD indications.

## 9. STATUS frame (8 bytes, display → phone)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | protocol version | `0x01` |
| 1 | 1 | firmware major | |
| 2 | 1 | firmware minor | |
| 3 | 1 | flags | bit0 display ready, bit1 bonded, bit2 charging, bit3 low battery |
| 4 | 1 | battery percent | 0–100, `0xFF` unknown |
| 5 | 2 | last seq | low 16 bits of the last accepted `NAV` seq |
| 7 | 1 | reserved | `0x00` |

Notified after each accepted frame and at least every 2 s; Read returns the same
8 bytes. The phone treats a missing STATUS for 5 s as a stale link, but keeps
the GATT connection until the supervision timeout.

Battery percent comes from a 10 kΩ / 10 kΩ divider on `BATTERY+` to GPIO 2
(`ORBIT_BATTERY_ADC_PIN` / `ORBIT_BATTERY_DIVIDER` in `firmware/platformio.ini`)
with a 100 nF cap from GPIO 2 to GND, mapped with a loaded-voltage curve
(4.10 V = 100% under display/BLE load, down to `ORBIT_LOW_BATTERY_MV` = 0%;
default 3.2 V boosted, 3.7 V stock BAT60B + LDO); `0xFF` means no valid
reading. Each 5 s window is the trimmed mean of 17 ADC samples spaced 25 ms
apart (~0.4 s): the 4 lowest and 4 highest are dropped, the middle 9 are
averaged, and the reading is rejected as invalid if that middle-9 spread
exceeds 120 mV. Valid voltages are smoothed 7:1 (~40 s) for display.
Low-battery flag bit3 is set when the reading is <= 15%, and firmware shuts
down cleanly (after a 2 s `LOW BATTERY` screen) when a valid reading is <=
`ORBIT_LOW_BATTERY_MV` and not charging.
Charging flag bit2 is set when the 5V-pin sense divider on GPIO 4 reports USB
power and the battery reading is valid. That sense divider is 4.7 kΩ from the
board's `5V` pin to GPIO 4 and 7.5 kΩ to GND (internal pull-down enabled),
about 2.9 V on USB versus about 2.3 V on battery only; threshold
`ORBIT_CHARGE_SENSE_MV=2550` with 50 mV hysteresis. On battery power the
board's 5V pin sits below USB 5 V because the cell feeds it through the BAT60
diode, so a simple divider works but must be above the threshold margin. The
500 mAh (KP 682030 3.7 V) capacity affects runtime, not percent mapping. On
the tested SuperMini GPIO 3 had no onboard VBUS divider, so the external
GPIO 4 divider is required for reliable charging detection.

## 10. Connection lifecycle

**Phone**

1. If a bonded device address is stored, connect to it directly.
2. Otherwise scan with `ScanFilter` on the service UUID for up to 30 s, show
   `Orbit-XXXX` + address + RSSI, and let the user pick. Store the address.
3. On connect: discover services, request `CONNECTION_PRIORITY_HIGH`, enable
   STATUS notifications, then CMD indications when the characteristic exists,
   and mark the display connected. Keep the write queue for NAV/APP/CALL. The
   current `APP` state is re-sent immediately, then an active call, then `TIME`
   and any pending `NAV` frame. `TIME` is refreshed every 5 minutes. v1 does not auto-write a stale NAV state when no
   journey is active; an active journey re-sends its last NAV/heartbeat after
   `APP`. Recording start re-reads active notifications so an already-running
   Maps journey paints immediately. Bonding is step 8 and is not implemented
   yet.
4. Serialize GATT operations: one outstanding write; wait for
   `onCharacteristicWrite` before the next. CMD indications are deduplicated by
   `seq` before calling `CallController`.
5. No `onCharacteristicWrite` within 2 s, or `onConnectionStateChange` with
   status 133/257: `close()`, back off 1, 2, 4, 8, 16, 30 s, then rescan.
6. Keep recording when the display is absent or disconnected. Stream when
   connected; reconnect in the background.

**Display**

1. On connect, accept one bonded phone; reject others.
2. Validate magic, version and length. Ignore unknown versions; do not crash.
3. Update the display and notify STATUS with the accepted `seq`.
4. Apply `APP` first: recording off → `START RECORDING`; recording on with no
   journey → `START JOURNEY`; journey active → latest `NAV` (or
   `JOURNEY ACTIVE / WAITING FOR MAPS` until one arrives).
5. On a visible navigation screen, turn the ring amber after 8 s without a
   `NAV`/heartbeat. Status screens stay green while linked. Clear the stored
   navigation state on `APP` off / journey end.
6. On disconnect, restart advertising.

**Pairing (open).** Default proposal: LE Secure Connections, Just Works, with
the `NAV`/`STATUS`/`CONFIG` characteristics write/read-encrypted. A physical
button on the display enables pairing for 60 s; otherwise pairing is disabled.
This prevents a nearby phone from painting fake turns without adding a keypad.
The trade-off is that Just Works is unauthenticated within that 60 s window.

## 11. Android permissions and service

Manifest:

```xml
<uses-feature android:name="android.hardware.bluetooth_le" android:required="true" />
<uses-permission android:name="android.permission.BLUETOOTH_SCAN"
    android:usesPermissionFlags="neverForLocation" />
<uses-permission android:name="android.permission.BLUETOOTH_CONNECT" />
<!-- Android 11 and below only -->
<uses-permission android:name="android.permission.BLUETOOTH" android:maxSdkVersion="30" />
<uses-permission android:name="android.permission.BLUETOOTH_ADMIN" android:maxSdkVersion="30" />
<uses-permission android:name="android.permission.ACCESS_FINE_LOCATION" android:maxSdkVersion="30" />
<!-- Calls -->
<uses-permission android:name="android.permission.READ_PHONE_STATE" />
<uses-permission android:name="android.permission.ANSWER_PHONE_CALLS" />
```

- Runtime request `BLUETOOTH_SCAN` + `BLUETOOTH_CONNECT` on API 31+; location on
  API 30 and below.
- Runtime request `READ_PHONE_STATE` (observe ringing/offhook/idle) and
  `ANSWER_PHONE_CALLS` (drop the call from the display button). The notification
  listener access already granted for Maps also sees the dialer's call
  notification from `com.android.incallui`, `com.android.contacts`,
  `com.android.phone`, `com.android.dialer`, `com.google.android.dialer` and
  `com.oplus.aicall`; it supplies the caller label. If `READ_PHONE_STATE` is
  unavailable, the app falls back to notification-derived ringing/active/ended.
- The same notification listener access is used to sync ongoing Maps
  navigation notifications for the `APP` journey flag; no extra permission is
  required. A Maps notification counts only while it is ongoing and has
  category `navigation`.
- Scanning and the GATT connection live in the existing foreground service so
  they survive the screen being off.
- Scan mode `LOW_LATENCY` while connecting; `LOW_POWER`/`autoConnect` for
  long-lived reconnection. Use a 30 s scan window rather than scanning forever.

## 12. Display behaviour (v1)

- Show the amber arrow glyph at 78% of its original size, the instruction
  label, the distance to the turn (`650 m`, `2.8 km`) and the ETA on separate
  lines so they are never confused. Label and distance form one sentence:
  `TURN LEFT` / `IN 650M`, `GO STRAIGHT` / `FOR 2.8KM`, `TAKE 1ST EXIT` /
  `IN 80M`, `KEEP RIGHT` / `IN 200M`. The smaller preposition (`IN` for
  turns/arrival, `FOR` for straight stretches) is drawn on the distance row,
  baseline-aligned with the large distance text. If `distance_m` is unknown
  (`0xFFFF`), the preposition is omitted. ETA below 60 min is `ETA 24 MIN`;
  from 60 min it is
  combined hours and minutes, e.g. `ETA 1HR 40M`. The glyph is scaled so it
  clears the instruction label.
- A battery badge (`BAT 82%` or `BAT --%` when unknown) is drawn at the top of
  every screen while the device is on, including NAV, status screens, the call
  overlay and the boot splash.
- `Arrive` → arrival icon, `ARRIVED`, no distance row.
- `Rerouting` → rerouting icon, `REROUTING`, no distance row (the phone still
  sends the last distance, but the display hides it).
- Status-only screens (`ARRIVED`, `REROUTING`, `OFF ROUTE`, `STARTING NAV`)
  omit the distance row; `DESTINATION` shows `DESTINATION` / `IN <distance>`.
- Action labels are verb-first where space allows: `TURN LEFT` / `TURN RIGHT`,
  `BEAR LEFT` / `BEAR RIGHT`, `MAKE A U-TURN`, `TAKE 1ST EXIT`,
  `TAKE ROUNDABOUT`, `KEEP LEFT` / `KEEP RIGHT`, `TAKE RAMP`, `TAKE EXIT`.
  `GO STRAIGHT` uses `FOR <distance>` instead of `IN` so a long straight
  section doesn't read like an imminent turn.
- Road names arrive on `ROAD` and are drawn as a small dim `ONTO <ROAD>` line
  at the bottom only for turn-like maneuvers (see section 7). No free-form
  instruction text is drawn; fixed status screens are
  drawn from the `APP` state: `START RECORDING / IN ORBIT APP` when recording
  is off, `START JOURNEY / IN GOOGLE MAPS` when recording is on but no Maps
  journey notification is active, and `JOURNEY ACTIVE / WAITING FOR MAPS` if a
  journey is active before its first `NAV` frame. Status text types on character
  by character when the screen appears.
- A maneuver change morphs the previous glyph into the new one over ~280 ms by
  interpolating stroke paths, widths and arrowhead geometry; frames arriving
  mid-morph continue from the in-between shape rather than jumping.
- A quiet journey (ongoing Maps notification, no new posts) keeps showing the
  last maneuver because the phone keeps heartbeating it. If the Maps
  notification is removed, the screen switches to `START JOURNEY` instead of
  lingering on stale data.
- The outer ring is a battery gauge on every screen, not a link/stale
  indicator: it starts at 12 o'clock and fills clockwise to the measured
  percentage, leaving a black gap for the remainder (100% closes the circle).
  Green above 70%, orange 25–70% (including 50–70%), red below 25%; unknown
  battery clears the ring. It updates when the next battery sample changes.
- While charging, bright white/green sparkles flow clockwise over the filled
  part of the ring. When charging starts, the entire screen is replaced for
  3 s with a large green battery icon (no card/overlay): its fill level follows
  the measured percentage and contains flowing water waves, rising bubbles and
  a white lightning bolt, with twinkling stars around the icon. Frames update
  only the moving star boxes and battery interior so the screen never flashes
  black between frames. After 3 s the latest screen is painted from the current
  NAV/call/clock/app state. The ring sparkles remain active while charging
  continues.
- While a call is ringing or active, the panel shows `INCOMING CALL` or
  `IN CALL`, the caller label (or `UNKNOWN CALLER` / `CONNECTED`), and
  `SHORT PRESS: DECLINE`. The call screen overrides navigation/status and
  restores the current screen when the call ends.
- Double press toggles the local clock screen (`LOCAL TIME`, 12-hour
  `hh:mm:ss` with `AM`/`PM` beneath it; seconds update every second without a
  full-screen clear, with the battery badge and battery ring). Double press
  again returns to the maps/status screen; calls still override the clock and
  restore it after the call ends.
- At boot the `ORBIT` logo animates in letter by letter (white flash settling
  to amber) with a sweeping underline and then the version; the splash is
  replaced after ~3 s by `WAITING / FOR PHONE` if no app has connected, or
  immediately by the current `APP`/`NAV` screen once the app connects.
  Power-off clears the panel GRAM before sleep so wake cannot flash the old
  navigation screen before the splash starts.

### Physical button (v1)

The button is active-low between `ORBIT_BUTTON_PIN` (default GPIO 5) and GND,
using the internal pull-up.

| Gesture | While ON | While OFF |
|---|---|---|
| Short press (<1.2 s) | During a call: send `CMD drop` immediately. Otherwise ignored after the double-press window. | Ignored. |
| Double press (two short presses within 350 ms) | Toggle the local clock screen; double press again returns to maps/status. During a call the single-press drop takes precedence. | Ignored. |
| Long press (≥1.2 s) | Put panel to sleep and enter ESP32 deep sleep. | Wake the ESP32 only if still held for ≥1.2 s; releasing early returns to deep sleep. |

The first boot after power is applied starts ON. Deep sleep turns the MCU off
and calls the panel's `displayOff()`, but with `BLK` tied to 3V3 the backlight
circuit stays powered and the glass may remain faintly lit. True zero-current
OFF requires a hardware power latch/MOSFET; wake uses `EXT0` low level on the
button pin, which must be an RTC GPIO (0–21).

## 13. What the phone sends

`LoggerService` already captures the notification. Classification stays on
Android:

```
title "650 m · Slight right"  -> maneuver 0x05, distance 650
title "80 m · Make a U-turn"   -> maneuver 0x17/0x18 from icon, else 0x08
subText "Arrive 6:24 pm"      -> eta_min = (arrival - now) / 60
title "Arriving"              -> maneuver 0x12, distance 0
title "Rerouting..."          -> maneuver 0x13
title "Starting navigation…"  -> maneuver 0x15
"Turn left onto MG Road"      -> ROAD label "MG Road"
"Turn right on Karikath Lane" -> ROAD label "Karikath Lane"
```

Never send the icon PNG. The icon is only a logging artifact for clustering
and the U-turn side reading; the display draws its own glyph from the enum.

Wall-clock time uses the separate `TIME` characteristic:

```
on connect / every 5 min -> TIME magic 0x4F, version 1, UTC epoch u32, tz offset i16
```

App state uses the separate `APP` characteristic:

```
recording on/off                -> APP bit0
Maps nav notification active    -> APP bit1 (category navigation + ongoing)
Maps nav notification removed   -> APP bit1 = 0 + NAV idle, screen START JOURNEY
quiet Maps journey              -> NAV heartbeat repeats last state every 5 s
```

Calls use the separate `CALL` characteristic:

```
Telephony CALL_STATE_RINGING  -> CALL 0x01 + label from call notification
Telephony CALL_STATE_OFFHOOK  -> CALL 0x02 + label
Telephony CALL_STATE_IDLE     -> CALL 0x03 (ended)
display short press during call -> CMD 0x01 -> TelecomManager.endCall()
```

## 14. Open decisions

1. **Bonding**: encrypted + pairing button (proposed) vs unencrypted v1.
2. **Auto-start recording when the display connects**: proposed *off*; keep
   recording independent of the display.
3. **Device ID in manufacturer data**: needed if more than one display could be
   nearby; harmless otherwise.
4. **Instruction text**: deferred to v2.
5. **Write Without Response**: only if the update rate grows; not needed at
   Maps' cadence.
6. **Call drop on OxygenOS/API 36+**: `TelecomManager.endCall()` is deprecated
   in API 36; verify it still returns true on the user's OnePlus CPH2723. If an
   OEM blocks it, becoming the default dialer / `InCallService` is the fallback
   but replaces the system dialer UI.
7. **True OFF**: deep sleep + `displayOff()` is implemented; a hardware power
   latch/MOSFET is needed to cut the panel backlight when `BLK` is tied to 3V3.

## 15. Verification plan

- nRF Connect: confirm the advertisement carries the service UUID, connect,
  write a 13-byte frame, observe STATUS notify.
- Unit tests for the frame encoder/decoder and the maneuver classifier.
- ESP32 serial log of every accepted frame; then the GC9A01 render.
- End-to-end: Maps navigation → phone → display, screen off, with the
  keep-alive service running.
- Status test: boot display while app is connected and recording off →
  `START RECORDING`; start recording with no Maps navigation → `START JOURNEY`;
  start a Maps journey → navigation screen. Let Maps go quiet for >60 s → last
  maneuver stays green. Cancel the Maps journey → `START JOURNEY` promptly.
  Reconnect phone → current method/status screen restored.
- Call test: real incoming call with Maps navigating → call overlay with caller
  label; answer/hang up → navigation (or current status screen) restored. Short
  press during ringing drops the call (verify `display_drop_call` audit entry).
  Physical button test: short press with no call ignored; long press turns the
  display off, long press wakes it, early release stays off.
- Clock test: connect app → TIME write logged in firmware serial; double press
  toggles `LOCAL TIME` with ticking 12-hour seconds `12:34:56 PM` → double
  press returns to the maps/status screen. Incoming call overrides clock;
  single press drops the call and ended restores the clock if still selected.
- Charging test: with battery and USB-sense dividers fitted, boot on USB →
  full-screen water-filled battery + stars animation appears for ~3 s then
  restores the splash/latest screen, ring sparkles keep flowing, STATUS bit2
  is set. Unplug USB → charging clears and sparkles stop; replug → animation
  appears again. Without the USB-sense divider (GPIO 4 reads ~0 mV), `g` in
  the serial monitor simulates charging and `s` prints the battery/USB
  millivolt diagnostics; `p` probes GPIO 1–7 to see which pins carry dividers.

## 16. Implementation status

| Piece | Where | State |
|---|---|---|
| UUIDs, NAV/CALL/CMD frame encode/decode | `android/.../ble/OrbitProtocol.kt` | done |
| Maneuver classifier + ETA | `android/.../ble/ManeuverClassifier.kt` | done |
| Mirrored-icon U-turn side | `android/.../capture/ManeuverIcon.kt` | done |
| Scan / connect / NAV+CALL write / reconnect | `android/.../ble/BleLink.kt` | done, no bonding |
| Call state + caller label | `android/.../call/CallMonitor.kt` | done, real-call verification pending |
| Call drop command | `android/.../call/CallController.kt` | done, device permission behavior pending |
| Runtime call permissions | `MainActivity` + `AndroidManifest.xml` | done |
| Notification → NAV frame | `LoggerService` → `BleLink` | done, `category == navigation` only |
| Active Maps journey tracking | `LoggerService` → `JourneyMonitor` | done, sync + post/remove |
| APP recording/journey state | `BleLink` + `OrbitProtocol` | done, reconnect resend |
| TIME sync + double-press clock screen | `BleLink` + `OrbitProtocol` + `firmware` | done, real-button and live-time verification pending |
| Call notifications → label | `LoggerService` → `CallMonitor` | done |
| 5 s heartbeat reuse | `RecordingService` | done, active journey included |
| Advertise + NAV/APP/CALL/STATUS/CMD + serial log | `firmware/src/main.cpp` | done |
| GC9A01 render + status screens + call overlay | `firmware/src/display.cpp` | done |
| Battery percent, badge + ring gauge, STATUS battery byte/bit3 | `firmware/src/battery.cpp`, `display.cpp` | done; GPIO 2 divider + 100 nF verified (spread ~0–2 mV) |
| Full-screen charging animation + ring sparkles + STATUS bit2 | `firmware/src/display.cpp`, `battery.cpp` | done; GPIO 4 USB-sense divider wiring pending (pin reads ~0 mV) |
| Physical button + deep sleep/wake | `firmware/src/main.cpp` | done, hardware wake/backlight check pending |
| Bonding / pairing button | both | **not started (step 8)** |

The link can be set up while the app is open, but navigation frames are only
produced while recording: the notification listener only dumps when a session
is active. Recording itself never depends on the display; if the display is
absent or disconnects, the logger keeps writing and the link reconnects with
1/2/4/8/16/30 s backoff.
