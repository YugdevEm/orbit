# Orbit firmware

ESP32-S3 SuperMini firmware for the handlebar display. This build covers
**step 3** (blink, BLE advertising, connect with nRF Connect) and **step 5**
(NAV write characteristic + STATUS notify) of the plan. The GC9A01 render
(step 4) is not here yet; the serial log is the display for now.

The wire contract lives in [`../docs/ble-protocol.md`](../docs/ble-protocol.md)
and is mirrored in [`include/orbit_protocol.h`](include/orbit_protocol.h) and
`android/.../ble/OrbitProtocol.kt`.

## What it does

- Blinks the onboard LED three times at boot, then holds it solid while a
  central is connected.
- Advertises as `Orbit-XXXX` (last two bytes of the BLE MAC) with the Orbit
  128-bit service UUID in the advertising packet.
- Accepts a 13-byte NAV write and prints the decoded frame over USB serial.
- Sends an 8-byte STATUS notify after each frame and every 2 s, once the
  client has subscribed.
- Logs the MTU, pairing result, bond/encryption state, and a readable
  disconnect reason.
- Prints a `stale` line when no frame has arrived for 5 s.
- Restarts advertising when the phone disconnects.
- `b` + Enter in the serial monitor erases stored bonds (they live in NVS and
  survive reflashing).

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

5. Subscribe to `STATUS` (`...0002`). It notifies `01 00 01 01 FF 01 00 00`
   (protocol 1, firmware 0.1, ready, battery unknown, last seq 1).

## Serial log

```
Orbit display firmware 0.1.1
[ble] advertising as Orbit-A1B2
[ble] service 4f524249-5400-4f52-4249-540000000000
[ble] use nRF Connect or the Orbit app, not Android Settings
[ble] write 13 bytes to NAV; status is notified on ...0002
[ble] press 'b' + Enter in this monitor to erase stored bonds
[ble] central connected: 44:13:56:18:2c:5a (MTU 23, bonded=0, encrypted=0)
[nav] #1 type=1 maneuver=0x03(right) flags=0x01 dist=650 eta=14 seq=1
[ble] MTU now 247 for 44:13:56:18:2c:5a
[nav] stale: no frame for 5001 ms (last seq 1)
```

## Wiring (for step 4, not used yet)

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

These are the default pins used by the common `TFT_eSPI` GC9A01 setup; confirm
against your module's silkscreen before soldering. The display is 240×240.

## Next steps

1. Step 4: draw a fixed arrow on the GC9A01 with `TFT_eSPI` or `esp_lcd`.
2. Render the NAV maneuver enum instead of the serial log.
3. Step 8: bonding (LE Secure Connections) and the pairing button.
