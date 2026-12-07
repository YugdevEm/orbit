# Orbit BLE protocol

Contract between the Android app (GATT **central/client**) and the ESP32-S3
display (GATT **peripheral/server**). The phone scans for the service UUID,
connects, and writes a compact navigation state. The display never receives
images or JSON; it renders the maneuver from an enum.

Status: **v1 implemented** in firmware `0.1.0` (advertise, NAV write, STATUS
notify, serial log) and app `0.3.0` (scan, connect, write, classify). Bonding,
the GC9A01 render and the `CONFIG` characteristic are still open.

## 1. Roles and discovery

```
ESP32-S3 (peripheral)                     Phone (central)
advertise service UUID  ───────────────▶  ScanFilter(service UUID)
GATT server             ◀──────────────▶  GATT client
                        ◀───────────────  NAV write (13 bytes)
                        ───────────────▶  STATUS notify (8 bytes)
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

`NAV` uses **Write With Response** in v1. At Maps' ~0.5–1 Hz update rate the
extra round trip is irrelevant, and `onCharacteristicWrite` gives a per-frame
ACK. `Write Without Response` can be added later with a sequence-based
fallback.

The 13-byte `NAV` frame fits the default 20-byte ATT payload, so the link works
without MTU negotiation. v1 does not request a larger MTU; add it when a `TEXT`
characteristic appears.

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
- **Heartbeat** (`0x02`) repeats the current state every 5 s. The display uses it
  as a liveness signal.
- **Idle** (`0x03`) clears the display when navigation ends.
- The phone keeps a single pending frame. If a write is in flight, the newer
  state replaces the pending one; intermediate frames are dropped. Only the
  latest state matters.
- `distance_m` saturates at 65534. `eta_min` is computed on the phone from the
  notification's `subText` (e.g. `Arrive 6:24 pm`), not sent as a clock time.
- If the title has no distance (e.g. `Head east`), send `0xFFFF`.
- The maneuver is classified from `title`, not from the icon: the same straight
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
| `0x0B` | roundabout, 3rd exit | `0x17–0xFF` | reserved |

## 4. STATUS frame (8 bytes, display → phone)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | protocol version | `0x01` |
| 1 | 1 | firmware major | |
| 2 | 1 | firmware minor | |
| 3 | 1 | flags | bit0 display ready, bit1 bonded, bit2 charging, bit3 low battery |
| 4 | 1 | battery percent | 0–100, `0xFF` unknown |
| 5 | 2 | last seq | low 16 bits of the last accepted `NAV` seq |
| 7 | 1 | reserved | `0x00` |

Read once after connect, then notify on change and at least every 2 s. The phone
treats a missing STATUS for 5 s as a stale link, but keeps the GATT connection
until the supervision timeout.

## 5. Connection lifecycle

**Phone**

1. If a bonded device address is stored, connect to it directly.
2. Otherwise scan with `ScanFilter` on the service UUID for up to 30 s, show
   `Orbit-XXXX` + address + RSSI, and let the user pick. Store the address.
3. On connect: discover services, request `CONNECTION_PRIORITY_HIGH`, enable
   STATUS notifications, then wait for the next state. v1 does not auto-write a
   stale state on reconnect; Maps posts again within a couple of seconds.
   Bonding is step 8 and is not implemented yet.
4. Serialize GATT operations: one outstanding write; wait for
   `onCharacteristicWrite` before the next.
5. No `onCharacteristicWrite` within 2 s, or `onConnectionStateChange` with
   status 133/257: `close()`, back off 1, 2, 4, 8, 16, 30 s, then rescan.
6. Keep recording when the display is absent or disconnected. Stream when
   connected; reconnect in the background.

**Display**

1. On connect, accept one bonded phone; reject others.
2. Validate magic, version and length. Ignore unknown versions; do not crash.
3. Update the display and notify STATUS with the accepted `seq`.
4. No `NAV`/heartbeat for 5 s: dim the last arrow. 15 s: show a waiting icon.
   60 s: clear to idle.
5. On disconnect, restart advertising.

**Pairing (open).** Default proposal: LE Secure Connections, Just Works, with
the `NAV`/`STATUS`/`CONFIG` characteristics write/read-encrypted. A physical
button on the display enables pairing for 60 s; otherwise pairing is disabled.
This prevents a nearby phone from painting fake turns without adding a keypad.
The trade-off is that Just Works is unauthenticated within that 60 s window.

## 6. Android permissions and service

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
```

- Runtime request `BLUETOOTH_SCAN` + `BLUETOOTH_CONNECT` on API 31+; location on
  API 30 and below.
- Scanning and the GATT connection live in the existing foreground service so
  they survive the screen being off.
- Scan mode `LOW_LATENCY` while connecting; `LOW_POWER`/`autoConnect` for
  long-lived reconnection. Use a 30 s scan window rather than scanning forever.

## 7. Display behaviour (v1)

- Show arrow + distance (`650 m`, `2.8 km`) + ETA (`24 min`).
- `Arrive` → arrival icon, distance 0.
- `Rerouting` → rerouting icon, keep the last distance dimmed.
- No instruction text in v1. A `TEXT` characteristic can be added later; the
  circular screen has little room for it.
- Stale state is dimmed, never blanked abruptly.

## 8. What the phone sends

`LoggerService` already captures the notification. Classification stays on
Android:

```
title "650 m · Slight right"  -> maneuver 0x05, distance 650
subText "Arrive 6:24 pm"      -> eta_min = (arrival - now) / 60
title "Arriving"              -> maneuver 0x12, distance 0
title "Rerouting..."          -> maneuver 0x13
title "Starting navigation…"  -> maneuver 0x15
```

Never send the icon PNG. The icon is only a logging artifact for clustering; the
display draws its own glyph from the enum.

## 9. Open decisions

1. **Bonding**: encrypted + pairing button (proposed) vs unencrypted v1.
2. **Auto-start recording when the display connects**: proposed *off*; keep
   recording independent of the display.
3. **Device ID in manufacturer data**: needed if more than one display could be
   nearby; harmless otherwise.
4. **Instruction text**: deferred to v2.
5. **Write Without Response**: only if the update rate grows; not needed at
   Maps' cadence.

## 10. Verification plan

- nRF Connect: confirm the advertisement carries the service UUID, connect,
  write a 13-byte frame, observe STATUS notify.
- Unit tests for the frame encoder/decoder and the maneuver classifier.
- ESP32 serial log of every accepted frame; then the GC9A01 render.
- End-to-end: Maps navigation → phone → display, screen off, with the
  keep-alive service running.

## 11. Implementation status

| Piece | Where | State |
|---|---|---|
| UUIDs, frame encode/decode | `android/.../ble/OrbitProtocol.kt` | done |
| Maneuver classifier + ETA | `android/.../ble/ManeuverClassifier.kt` | done, 15 unit tests |
| Scan / connect / write / reconnect | `android/.../ble/BleLink.kt` | done, no bonding |
| UI status + device picker | `MainActivity` + `activity_main.xml` | done |
| Notification → NAV frame | `LoggerService` → `BleLink` | done, `category == navigation` only |
| 5 s heartbeat reuse | `RecordingService` | done |
| Advertise + NAV/STATUS + serial log | `firmware/src/main.cpp` | done |
| GC9A01 render | `firmware` | **not started (step 4)** |
| Bonding / pairing button | both | **not started (step 8)** |

The link can be set up while the app is open, but navigation frames are only
produced while recording: the notification listener only dumps when a session
is active. Recording itself never depends on the display; if the display is
absent or disconnects, the logger keeps writing and the link reconnects with
1/2/4/8/16/30 s backoff.
