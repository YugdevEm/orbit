# Orbit firmware

ESP32-S3 SuperMini firmware for the handlebar display. Firmware `0.2.7` covers
**step 3** (blink, BLE advertising, connect with nRF Connect), **step 4**
(GC9A01 render of the maneuver), **step 5** (NAV write characteristic + STATUS
notify), app-state screens (`APP` recording/journey flags), calls (CALL overlay
+ CMD drop command) and the physical button. It also adds long-ETA formatting,
scaled amber maneuver glyphs, the always-on battery badge, the ORBIT boot
animation, typed status screens, glyph morphing, the double-press 12-hour local
clock synced by `TIME`, battery percent in `STATUS` (with the 10 kΩ/10 kΩ
battery divider wired), and the full-screen charging animation with flowing
ring sparkles (when the charger VBUS sense divider is wired). `0.2.0` adds
battery-life tuning (80 MHz CPU, 20 MHz panel SPI, -12 dBm BLE TX, slow
advertising, requested 100–200 ms connection interval). `0.2.1` configures the
boosted 5 V supply path used with the IP5306 power-bank module: low-battery
shutdown at 3.2 V, gauge mapped to 3.2–4.2 V, and charging sense taken from the
module/charger Type-C VBUS rather than the boosted 5 V rail. `0.2.2` spells out
the navigation instruction above the distance (`TURN LEFT` / `IN 200M`,
`KEEP RIGHT` / `IN 500M`, `GO STRAIGHT` / `FOR 2.8KM`) and hides the
distance row on status-only screens (`ARRIVED`, `REROUTING`, `OFF ROUTE`).
`0.2.3` accepts a 20-byte `ROAD` write (...0008) and draws a small dim
`ONTO <ROAD>` line beneath the distance on turn-like maneuvers only; straight
stretches and status screens stay clean. `0.2.7` changes the battery gauge to a
loaded-voltage curve (4.10 V = 100% under the display/BLE load, 0% at the
configured shutdown voltage) so a full cell no longer reads ~80% and then
plunge to ~50% after a few minutes. On the stock BAT60B + LDO path, set
`-DORBIT_LOW_BATTERY_MV=3700`; the gauge bottom follows that automatically.
The serial log still mirrors every frame, so a panel problem is never a blind
spot.

The wire contract lives in [`../docs/ble-protocol.md`](../docs/ble-protocol.md)
and is mirrored in [`include/orbit_protocol.h`](include/orbit_protocol.h) and
`android/.../ble/OrbitProtocol.kt`. The full circuit diagram is
[`../docs/orbit-circuit-diagram.svg`](../docs/orbit-circuit-diagram.svg) with
the net-label schematic
[`../docs/orbit-schematic.svg`](../docs/orbit-schematic.svg) and connection
tables and low-battery notes in
[`../docs/hardware-wiring.md`](../docs/hardware-wiring.md).

## What it does

- Blinks the onboard LED three times at boot, then holds it solid while a
  central is connected.
- Advertises as `Orbit-XXXX` (last two bytes of the BLE MAC) with the Orbit
  128-bit service UUID in the advertising packet.
- Accepts a 13-byte NAV write, prints the decoded frame over USB serial, and
  draws the maneuver on the GC9A01 (amber glyph scaled to 78%, instruction
  label, turn distance, and ETA on separate lines). The label and distance read
  together as one phrase: `TURN LEFT` / `IN 200M`, `GO STRAIGHT` /
  `FOR 2.8KM`, `TAKE 1ST EXIT` / `IN 80M`. The smaller `IN` or `FOR` sits on
  the distance line, baseline-aligned with the large distance text. Straight
  stretches use `FOR`; turns and arrival use `IN`. If the phone sends no
  distance, the preposition is omitted. When the phone sends a road name on
  `ROAD`, turn-like maneuvers add a small dim `ONTO MG ROAD` line at the
  bottom, truncated with `..` if long; straight and status screens hide it.
  ETA below 60 min stays `ETA 45 MIN`; 60 min or more uses combined
  `ETA 1HR 40M`.
- Draws the outer ring as a battery gauge on every screen: starts at 12 o'clock
  and fills clockwise to the measured percentage, leaving the black gap for the
  remainder (100% closes the circle). Green above 70%, orange 25–70%, red below
  25%; unknown battery clears the ring. This replaces the old link/stale ring.
- While charging, bright sparkles flow clockwise along the filled part of the
  battery ring. When charging starts, the entire screen is replaced for 3 s
  (no card/overlay): a large green battery icon fills to the measured level
  with flowing water waves, rising bubbles and a white lightning bolt, with
  twinkling stars around it. Only the moving star boxes and battery interior
  are repainted per frame (no full-screen clear), so the animation does not
  blink/flash. After 3 s the latest screen is painted from the current
  NAV/call/clock/app state; the ring sparkles continue while charging.
- Shows a battery badge (`BAT 82%` or `BAT --%` when unreadable) at the top of
  every screen while the device is on, including NAV and the call overlay.
  It turns amber at 20% and red at 10%.
- Accepts an 8-byte APP write (recording on/off + active Maps journey) and
  shows `START RECORDING / IN ORBIT APP` while recording is off,
  `START JOURNEY / IN GOOGLE MAPS` while recording is on with no active Maps
  journey, or `JOURNEY ACTIVE / WAITING FOR MAPS` until the first NAV frame.
  Status text types on character by character when a status screen appears.
  During an active journey a quiet Maps notification keeps the last navigation
  frame on screen; cancelling the journey clears it.
- When the maneuver changes mid-route, the old glyph morphs into the new one
  over ~280 ms (strokes, arrowheads and angles interpolate) instead of being
  swapped instantly; a new frame arriving mid-morph blends from the current
  in-between shape.
- Accepts an 8-byte TIME write (UTC epoch seconds + phone UTC offset) and keeps
  the clock ticking locally. Double press toggles a `LOCAL TIME` screen showing
  12-hour `hh:mm:ss` with `AM`/`PM` below it (`00` → `12`; the `t` test time is
  `12:34:56` `PM`), the battery badge and the battery ring; double press again
  returns to the current maps/status screen. A call overlay still overrides the
  clock.
- Accepts a 20-byte CALL write (ringing / active / ended + caller label) and
  shows a full-screen call overlay with the caller label and
  `SHORT PRESS: DECLINE`; ending the call restores the current navigation or
  status screen.
- Boot animation: `ORBIT` letters pop in one at a time in white then settle to
  amber, a short underline sweeps in, and the version appears before the ~3 s
  splash changes to `WAITING / FOR PHONE` if no app has connected; APP/NAV data
  switches the screen as soon as it arrives. Power-off clears the panel GRAM
  before sleep so waking from deep sleep cannot flash the previous map frame.
- Sends an 8-byte STATUS notify after each frame and every 2 s, once the
  client has subscribed. Byte 4 carries measured battery percent (or `0xFF`
  unknown); the STATUS flags set bit2 while charging (USB present on the 5V
  sense divider and the battery reading is valid) and bit3 when a valid reading
  is <= 15%.
- **Low-battery shutdown:** at boot and in the main loop, a valid battery
  reading at or below `ORBIT_LOW_BATTERY_MV` (default **3200 mV** for the
  boosted 5 V path; use 3700 mV on the stock BAT60B + LDO path) while not
  charging shows `LOW BATTERY / CHARGE ME` for 2 s, clears the panel and enters
  deep sleep (long-press the button to wake). On the boosted path the module
  handles the cell down to ~3.0 V; on the stock path the cell is almost empty
  around 3.7 V, so the device shuts down cleanly instead of reset-looping on
  the boot splash. The boot check finishes one ADC window before initialising
  the panel/BLE; a low cell skips the splash entirely.
- **Power tuning:** CPU 80 MHz, panel SPI 20 MHz, BLE TX -12 dBm, advertising
  500–1000 ms while idle, and a requested 100–200 ms connection interval with
  latency 1 and 8 s supervision timeout. The connection interval is a
  peripheral hint and the phone decides the final value; watch the
  `[ble] conn params:` log. The Android app's
  `requestConnectionPriority(CONNECTION_PRIORITY_HIGH)` can hold the link at
  ~11 ms, so change it to `BALANCED`/`LOW_POWER` if the log shows ~11 ms.
- Exposes an 8-byte CMD indicate characteristic for the button's drop-call
  command.
- Handles the physical button: short press during a call sends `CMD drop`
  immediately; double press toggles the local clock screen (two short presses
  within 350 ms); long press turns the display off (deep sleep), and a long
  press while off wakes it. Releasing after a short press while off returns to
  sleep.
- Logs the LCD init result, the MTU, pairing result, bond/encryption state,
  and a readable disconnect reason.
- Prints a `stale` line when no frame has arrived for 8 s.
- Restarts advertising when the phone disconnects.
- `b` + Enter in the serial monitor erases stored bonds (they live in NVS and
  survive reflashing).
- `n` + Enter steps through every maneuver glyph on the panel, `q` returns to
  live frames. See "Icon check" below.
- `c` + Enter toggles a simulated ringing call (`TEST CALLER`), so the call
  overlay and restore path can be checked without a real call. `d` + Enter
  simulates a short button press (sends CMD drop only while a call is active).
  `k` + Enter toggles the clock screen and `t` + Enter sets a test time of
  `12:34:56` (shown as `12:34:56` `PM`) for checking the clock without the phone
  app. `g` + Enter toggles the charging state for testing the full-screen
  charging animation and ring sparkles without powering the board from USB.
  `s` + Enter prints the latest battery/USB diagnostic millivolts; `p` + Enter
  probes the free ADC1 pins (GPIO 1, 2, 3, 6, 7) and GPIO 4 and prints average
  mV and spread for each, to identify which header pin actually carries a
  divider.

## Build and flash

Install PlatformIO once:

```bash
pipx install platformio
# or: python3 -m pip install --user platformio
```

Then, with the board connected over USB-C:

```bash
cd firmware
pio run -t upload
pio device monitor
```

The ESP32-S3 SuperMini uses native USB, so the port is usually
`/dev/cu.usbmodem*` on macOS. If upload fails, hold **BOOT**, tap **RST**,
release **BOOT**, and retry.

Pin note: the onboard LED is GPIO 48 on most SuperMini boards. If nothing
blinks, change `-DORBIT_LED_PIN=48` in `platformio.ini` to `47` or `38` and
rebuild.

## Troubleshooting

### "It pairs, then disconnects after 1–2 seconds"

That is expected if you tapped the device in **Android Settings → Bluetooth**.
The system Bluetooth screen is not a client for a custom GATT service: it
bonds, opens a short GATT link to read the device, then drops it because no
system profile uses it. Pairing (the bond) is kept; the link is not. The
serial log shows:

```
[ble] central disconnected: remote user terminated (the phone closed the link) (0x13) after 812 ms
[ble] hint: a short 0x13 drop is normal when the phone's system Bluetooth screen connected.
```

`0x13` is HCI *Remote User Terminated Connection* — the phone closed the link;
the ESP32 did not crash or time out.

To hold a connection:

1. In Android Settings, **Forget** `Orbit-XXXX` if it is listed under paired
   devices. A stale bond is the usual cause of an immediate `0x13` or `0x06`.
2. Open **nRF Connect**, scan, and connect. Keep its device page open.
3. Or select the display from the Orbit app; the app keeps its own GATT link.

If nRF Connect also drops it, the new log lines tell you why. `pairing FAILED`
with `0x06 PIN or key missing` or `0x3D MIC failure` means a bad stored bond:
type `b` + Enter in the monitor to delete all bonds, then forget the device on
the phone and reconnect.

## nRF Connect test (step 3 + 5)

1. Open nRF Connect and scan. You should see `Orbit-XXXX` advertising the
   service `4f524249-5400-4f52-4249-540000000000`.
2. Connect. The serial monitor prints `[ble] central connected`.
3. Open the `NAV` characteristic
   (`...0001`) and write this 13-byte frame (hex):

   ```
   4F 01 01 03 01 8A 02 0E 00 01 00 00 00
   ```

   That is: state, maneuver `0x03` (right), navigating, 650 m, 14 min, seq 1.
4. The monitor prints:

   ```
   [nav] #1 type=1 maneuver=0x03(right) flags=0x01 dist=650 eta=14 seq=1
   ```

5. Subscribe to `STATUS` (`...0002`). It notifies `01 00 02 01 FF 01 00 00`
   (protocol 1, firmware 0.2, ready, battery unknown, last seq 1). With a
   valid battery divider reading, byte 4 is `00`..`64` (0–100%) instead of
   `FF`, byte 3 sets `0x08` when the reading is <= 15%, and sets `0x04` while
   the USB sense divider reports charging.
6. To test the status screens, write 8 bytes to `APP` (`...0006`):
   - recording off: `4F 01 00 00 01 00 00 00` → `START RECORDING / IN ORBIT APP`
   - recording on, no journey: `4F 01 01 00 02 00 00 00` → `START JOURNEY / IN GOOGLE MAPS`
   - recording on, journey active: `4F 01 03 00 03 00 00 00` → keeps the latest
     navigation screen (or `JOURNEY ACTIVE / WAITING FOR MAPS` before NAV).
   The monitor prints `[app] recording=... journey=... flags=... seq=...`.
7. To test the call overlay, write 20 bytes to `CALL` (`...0004`), for example
   ringing with label `Asha Rao`:
   `4F 01 01 08 41 73 68 61 20 52 61 6F 00 00 00 00 00 00 00 00`.
   The panel switches to the call screen. Write `4F 01 03 00` followed by 16
   zero bytes to end it and restore navigation (or the current status screen).
8. Subscribe to `CMD` (`...0005`) indications, then press the physical button
   during a call; the monitor prints `[btn] drop call -> CMD seq=1 (...)` and
   nRF Connect receives `4F 01 01 00 01 00 00 00`.

## Icon check without Maps

You do not need a navigation session to review the glyphs:

- `n` + Enter draws the next maneuver icon (`GO STRAIGHT`, `TURN LEFT`,
  `TURN RIGHT`, `BEAR LEFT`, `BEAR RIGHT`, `SHARP LEFT`, `SHARP RIGHT`,
  `MAKE A U-TURN`, `U-TURN LEFT`, `U-TURN RIGHT`, `TAKE 1ST/2ND/3RD EXIT`,
  `TAKE ROUNDABOUT`, `MERGE`, `KEEP LEFT`, `KEEP RIGHT`, `TAKE RAMP`,
  `TAKE EXIT`, `ARRIVED`, `REROUTING`, `OFF ROUTE`, `STARTING NAV`,
  `DESTINATION`). Distance-bearing instructions show `IN 250M`, except
  straight-ahead which shows `FOR 250 M`; status-only screens omit the
  distance.
  The serial log names the protocol code and canonical maneuver text.
- `q` + Enter stops previewing and returns the panel to live frames.

How they are drawn (`src/display.cpp`):

| Maneuver | Glyph |
|---|---|
| straight, start | arrow up |
| left / right | L-shaped arrow, elbow then head to the side |
| slight left / right | arrow up, tilted ±30° |
| sharp left / right | arrow tilted ±120° (back and to the side) |
| U-turn, side unknown | U shape bending right, arrowhead coming back down (left-hand traffic) |
| U-turn left / right | U shape bent to the side Maps showed, arrowhead on the return arm |
| roundabout 1/2/3, other | ring with an exit arrow and the exit number inside |
| merge, highway entrance | straight arrow with a lane joining from the right |
| fork / keep left-right | straight arrow with the other lane branching away |
| highway exit | straight arrow peeling off (left, left-hand traffic) |
| arrive, destination | target ring |
| rerouting | circular arrow |
| off route | cross |

The phone usually knows which way a U-turn bends: Maps omits it from the
title but mirrors the large icon, so the app sends `0x17` (left) or `0x18`
(right). When the icon cannot be read it sends generic `0x08`, and
`LEFT_HAND_TRAFFIC` in `src/display.cpp` picks the default (right for India).
The same constant sets the highway-exit side. Set it to `false` for right-hand
traffic and both defaults flip.

## Serial log

```
Orbit display firmware 0.2.6 (CPU 80 MHz)
[bat] ADC GPIO2, divider 2.00:1 (max 6.60 V at battery)
[bat] charge sense GPIO4, threshold 2550 mV
[lcd] GC9A01 ready (SCLK 12, MOSI 11, CS 10, DC 9, RST 8)
[ble] tx power -12 dBm
[ble] advertising interval 500-1000 ms
[ble] advertising as Orbit-A1B2
[ble] service 4f524249-5400-4f52-4249-540000000000
[ble] use nRF Connect or the Orbit app, not Android Settings
[ble] write 13 bytes to NAV; status is notified on ...0002
[ble] write 20 bytes to CALL ...0004; CMD ...0005 indicates button events
[ble] write 8 bytes to APP ...0006 (recording + active Maps journey)
[ble] write 8 bytes to TIME ...0007 (UTC epoch seconds + UTC offset minutes)
[ble] press 'b' + Enter in this monitor to erase stored bonds
[ble] central connected: 44:13:56:18:2c:5a (MTU 23, bonded=0, encrypted=0)
[app] recording=1 journey=1 flags=0x03 seq=1
[time] epoch=1700000000 tz=330 min
[nav] #1 type=1 maneuver=0x03(right) flags=0x01 dist=650 eta=14 seq=2
[app] recording=1 journey=0 flags=0x01 seq=3
[nav] #2 type=3 maneuver=0x00(none) flags=0x00 dist=65535 eta=65535 seq=4
[bat] 4.08 V 86% (pin 2040 mV, spread 3 mV)
[bat] charging=1 (usb 2890 mV, battery 4080 mV)
[call] state=ringing labelLen=8 label="Asha Rao"
[btn] short press during call
[btn] drop call -> CMD seq=1 (OK)
[call] state=ended labelLen=0 label=""
[ble] MTU now 247 for 44:13:56:18:2c:5a
```

## Wiring (used by step 4)

### GC9A01 display

GC9A01 7-pin SPI module to the ESP32-S3 SuperMini:

| GC9A01 | ESP32-S3 | Note |
|---|---|---|
| VCC | 3V3 | module regulator; do not use 5 V on the 3.3 V-only clones |
| GND | GND | |
| SCL | GPIO 12 | SPI SCK |
| SDA | GPIO 11 | SPI MOSI |
| CS | GPIO 10 | |
| DC | GPIO 9 | |
| RST | GPIO 8 | |
| BLK | 3V3 | most 7-pin modules have no dimming pin |

The pins live in `src/display.cpp`; the panel is driven with
[Arduino_GFX](https://github.com/moononournation/Arduino_GFX), which takes the
wiring in code, so there is no `User_Setup` file to edit. The display is
240×240.

### Battery voltage sense (GPIO 2)

The SuperMini exposes `BATTERY+` / `BATTERY-` pads and a battery LED, but the
pinout diagram does not show a built-in battery-voltage divider to any GPIO.
Add one externally:

- `BATTERY+` → 10 kΩ → **GPIO 2** → 10 kΩ → `BATTERY-` / GND
- **Fit 100 nF from GPIO 2 to GND at the pin.** Without it the high-impedance
  divider node picks up USB/charger and display noise: the trimmed spread
  exceeds 120 mV and the firmware reports `BAT --%` (`no valid battery ...
  spread ... mV`). With the cap the observed spread is 0–2 mV.
- GPIO is configured by `-DORBIT_BATTERY_ADC_PIN=2` and
  `-DORBIT_BATTERY_DIVIDER=2.0f` in `platformio.ini`. GPIO 2 is free on this
  build (display uses 8–12, button 5, LED 48, USB sense 4).
- Each 5 s window is the trimmed mean of 17 ADC samples spaced 25 ms apart
  (~0.4 s): the 4 lowest and 4 highest readings are dropped, the middle 9 are
  averaged, and readings whose middle-9 spread exceeds 120 mV are rejected.
  Valid values are then smoothed 3:1 for the display. This replaced an earlier
  single microsecond burst of 8 reads, which aliased load ripple into the 5 s
  samples and could make the percentage glide downward like a countdown.
- The divider draws about 0.21 mA at 4.2 V (negligible against a 500 mAh cell)
  and scales 4.2 V to 2.1 V, inside the ESP32-S3 ADC range with `ADC_11db`.
- Percentage follows a **loaded-voltage** 1S discharge curve because the cell
  is measured while the display and BLE are drawing current. The usable range
  is `ORBIT_BATTERY_FULL_MV` (default 4.10 V, where a freshly charged cell sits
  under load) down to `ORBIT_BATTERY_EMPTY_MV` (default
  `ORBIT_LOW_BATTERY_MV`: 3.2 V boosted or 3.7 V stock). A rested 4.2 V cell
  now starts at 100%; 4.08 V reads ~99%, 3.90 V reads ~85%, and 3.70 V reads
  ~52%. The capacity sets runtime, not state-of-charge percentage. If a
  multimeter ever shows a fixed offset, set `-DORBIT_BATTERY_CAL_MV=<mV>`;
  otherwise treat the gauge as an estimate.
- For the KP 682030 3.7 V 500 mAh Li-Po cell, 1C is 500 mA and 0.5C is 250 mA
  (roughly 1 h and 2 h to charge from empty, ignoring CV taper). Keep the
  charger at or below 1C.
- Until the divider is wired, leave it disabled with
  `-DORBIT_BATTERY_ADC_PIN=-1` or expect `BAT --%` / an unconnected-input
  reading. The serial monitor prints `[bat]` when the reading is first valid,
  changes percent, or every 60 s.
- If the percentage drifts again, compare the `[bat]` line's `pin ... mV` with
  a multimeter on `BATTERY+`/GND at the same moment. If the cell itself sags,
  check the cell, leads and connectors; if the meter holds ~4.0 V while the pin
  reading drops, check the 100 nF cap and the junction-to-GPIO 2 joint.
- **USB-C charger:** the board has `BATTERY+`/`BATTERY-` pads, an onboard
  USB-C charger and a `BATTERY LED`; the `BOOST` jumper selects 100 mA or
  300 mA charge current. Verify charge current with the 500 mAh KP 682030 cell
  before relying on it indoors/unattended. Charging is detected through the 5V sense
  divider on GPIO4 below; the charger IC itself has no documented status GPIO.

### Charging / USB-present sense (GPIO 4)

Charging is detected from the charger’s 5 V input, not from the Orbit board’s
`5V` pin. With the IP5306/boost module installed, the board `5V` pin is ~5 V
even on battery, so sensing it would report charging permanently and disable
low-battery shutdown. On the stock board the `5V` pin sits at cell voltage
minus the BAT60 diode drop (~3.5–4.0 V) on battery and 5 V on USB; that old
arrangement also works only without a boost.

Tap the module Type-C VBUS (or external TP4056 input 5 V) through:

- Charger VBUS → **4.7 kΩ** → **GPIO 4** → **7.5 kΩ** → `GND`
- Add 100 nF from GPIO 4 to `GND` to reject charger/switching noise.
- The firmware enables GPIO 4's internal pull-down, so an unwired pin reads 0 V
  instead of floating. With the divider fitted it reads ~3.0 V when the
  charging cable is plugged in and 0 V on battery. The threshold is 2550 mV
  with 50 mV of hysteresis (`ORBIT_CHARGE_SENSE_PIN=4`,
  `ORBIT_CHARGE_SENSE_MV=2550` in `platformio.ini`). Disable with
  `-DORBIT_CHARGE_SENSE_PIN=-1`.
- Never connect VBUS directly to GPIO 4; the ESP32-S3 pin is 3.3 V only.
- The divider draws ~0.4 mA while charging; choose higher resistor values only
  if you accept a smaller threshold margin.
- On the tested SuperMini, GPIO 3 was not connected to VBUS (it floated near
  0 V with USB plugged in), so do not assume an onboard VBUS divider exists.
- If USB is plugged in and `s` shows `usb` near 0 mV (and `p` shows
  `GPIO4: 0 mV avg, spread ~5 mV`), the divider is not reaching GPIO 4 — the
  internal pull-down holds an unwired/open pin at 0 V. Measure the `5V` header
  pin (~5 V on USB) and GPIO 4 (~2.9 V with the divider fitted) to find the
  open joint or wrong pin. Charging detection also requires a valid battery
  reading.
- While charging, the ring shows clockwise-flowing white/green sparkles over
  the filled percentage arc. When USB power is first detected (and the battery
  reading is valid), the whole screen is replaced for 3 s with a large green
  battery icon whose fill shows flowing water/bubbles and a white lightning
  bolt, surrounded by twinkling stars (no card or percent text). The timeout
  then repaints the latest NAV/call/clock/app screen. `STATUS` bit2 (`0x04`)
  is set during charging.
- `g` + Enter in the serial monitor toggles simulated charging (useful before
  the divider is wired); `s` + Enter prints the latest battery and USB
  millivolt readings. With no battery divider the full-screen animation still
  appears for a simulated charge (shown half-filled) and the unknown ring
  stays empty.

### Physical button

Wire a momentary push button between **GPIO 5** and **GND** (the firmware
enables the internal pull-up; no external resistor needed). Set
`-DORBIT_BUTTON_PIN=<gpio>` in `platformio.ini` if a different free pin is used;
it must be an RTC GPIO (0–21) for deep-sleep wake. Do not use the strapping
pins 0/3/45/46 if boot behaviour matters; GPIO 5 is free on the SuperMini after
the GC9A01 pins (8–12) and LED (48).

- **Short press** (<1.2 s): while a call overlay is active, sends `CMD drop`
  immediately; otherwise resolves as a single click after the 350 ms
  double-press window and is ignored.
- **Double press** (two short presses within 350 ms): toggles the local clock
  screen (`LOCAL TIME`, 12-hour `hh:mm:ss` with `AM`/`PM`); double press again
  returns to the current maps/status screen. Calls still override the clock,
  and a short press during a call still drops it.
- **Long press** (≥1.2 s): while ON, puts the panel into `displayOff()` and the
  ESP32 into deep sleep; while OFF, wakes on press and stays ON only if held for
  the same 1.2 s. Releasing earlier returns to deep sleep.
- **Power caveat**: with `BLK` tied to 3V3, `displayOff()` puts the controller
  to sleep but the backlight circuit is still powered and the glass may remain
  faintly lit. Deep sleep drops the ESP32 but not the panel supply. True
  zero-current OFF needs a hardware power latch/MOSFET on the panel supply;
  the button logic is ready for it.

### "Backlight only or stuck on the ORBIT splash on battery"

On a ~3.6 V cell this is usually power, not firmware: the SuperMini has no
boost, so the `5V` rail is Vcell − BAT60B drop and the ME6217C33 LDO is in
dropout. Display/BLE current spikes sag 3V3 into a reset loop. Measure the cell
at `BATTERY+`, the `5V` pin and the `3V3` pin while it fails; if `3V3` drops
below ~3.1–3.2 V, charge the cell (treat ~3.7 V as the floor) or add bulk
capacitance. Firmware `0.2.1` lowers the peak loads and, on the boosted 5 V
path, shuts down cleanly at ≤ 3.20 V with `LOW BATTERY / CHARGE ME` instead of
reset-looping; on the stock BAT60B + LDO path set `ORBIT_LOW_BATTERY_MV=3700`
to shut down at ≤ 3.70 V. If it still freezes on `O`, the cell sagged below
the threshold before the first ADC window finished (or the battery
divider/boost output is invalid, so shutdown cannot trigger). Note that the
shutdown check only skips while the GPIO 4 charge-sense divider reports
charging; with GPIO 4 unwired, plugging USB into a low cell will still shut
down after 2 s. The boost must supply the board `5V` pin through a Schottky
diode (see `../docs/orbit-ip5306-wiring.svg`); a 1S buck-boost to 3.3 V is
better if budget allows. Details and fixes: `../docs/hardware-wiring.md`.

### "Backlight is on but the screen is blank"

That was firmware 0.1.1: it had no display driver, so the panel was never
initialised. 0.1.2 onward prints `[lcd] GC9A01 ready` at boot and paints the
splash, then `WAITING FOR PHONE`.

If a 0.1.2+ build still shows nothing:

1. Check the boot log for `[lcd] GC9A01 init FAILED`.
2. SCL/SDA are the panel's SPI clock/data — `SCL → GPIO 12`, `SDA → GPIO 11`.
   Swapping them gives a lit but blank panel.
3. A lit but **white** screen usually means the module needs inverted colours:
   call `gfx->invertDisplay(true)` after `begin()` in `src/display.cpp`.
4. Power the module from **3V3**, not 5 V, and keep the ground shared with the
   ESP32.

## Next steps

1. Hardware: the 10k/10k battery divider on GPIO 2 with 100 nF is verified
   (~4.00 V / 80% stable, pin spread 0–2 mV, including while USB is plugged).
   Still to do: wire and verify the 4.7k/7.5k charge-sense divider from the
   module/charger Type-C VBUS to GPIO 4 — do not tap the boosted 5 V rail.
   Then verify the charging animation/sparkles and STATUS bits.
2. Confirm whether the SuperMini's USB-C charger is safe for the 500 mAh
   KP 682030 Li-Po and measure its charge current (check the `BOOST` jumper
   choice).
3. Ride test: confirm the arrow/distance track real Maps maneuvers, the scaled
   amber glyph clears the instruction label (`TURN LEFT` / `IN 200M`,
   `GO STRAIGHT` / `FOR 2.8KM`), and long ETA shows `ETA 1HR 40M`.
4. Real-call test: verify the caller label on the OnePlus CPH2723 and that the
   app's `ANSWER_PHONE_CALLS` permission allows `TelecomManager.endCall()`.
5. Wire the button and decide whether to add a panel power latch for true OFF
   (deep sleep alone does not cut the 3V3 backlight).
6. Verify the new status screens on the mounted display: recording off, no
   journey, quiet ongoing journey, and cancel journey restoring `START JOURNEY`.
7. Step 8: bonding (LE Secure Connections) and the pairing button.
8. PWM the BLK pin for night dimming once the panel is on a free GPIO.
