# Orbit hardware wiring

Full circuit diagram: [`orbit-circuit-diagram.svg`](orbit-circuit-diagram.svg)
(open in a browser or viewer). Net-label schematic:
[`orbit-schematic.svg`](orbit-schematic.svg). Boost/power-bank module wiring
(experimental fast-charge build):
[`orbit-ip5306-wiring.svg`](orbit-ip5306-wiring.svg). This page is the
connection table, bill of materials and the low-battery boot-failure notes that
go with it.

Board: **ESP32-S3 SuperMini** (ESP32-S3FH4R2, 4 MB flash, no PSRAM, native USB,
ME6217C33 3.3 V LDO, TP4054 charger, BAT60B Schottky from `BATTERY+` to the
`5V` rail). Display: **GC9A01** 240×240 round IPS, 7-pin SPI module. Cell:
**KP 682030** 3.7 V 500 mAh 1S Li-Po.

## Connections

### GC9A01 display

| GC9A01 | ESP32-S3 SuperMini | Note |
|---|---|---|
| VCC | 3V3 | 3.3 V only — do not feed 5 V to 3.3 V-only clones |
| GND | GND | shared ground with the board |
| SCL | GPIO 12 | SPI SCK |
| SDA | GPIO 11 | SPI MOSI |
| CS | GPIO 10 | chip select |
| DC | GPIO 9 | data/command |
| RST | GPIO 8 | reset |
| BLK | 3V3 | backlight always on (no dimming pin on most modules) |

### Battery voltage sense (GPIO 2)

| From | Component | To |
|---|---|---|
| `BATTERY+` | 10 kΩ (R1) | node `BAT_SENSE` → GPIO 2 |
| node `BAT_SENSE` | 10 kΩ (R2) | GND / `BATTERY−` |
| node `BAT_SENSE` | 100 nF (C1) | GND |

2:1 divider: 4.2 V cell → 2.1 V at the pin. The 100 nF cap at the pin is
required; without it the high-impedance node picks up charger/display noise
and the firmware rejects the reading (`spread > 120 mV`).

### USB-present / charging sense (GPIO 4)

| From | Component | To |
|---|---|---|
| `5V` header pin | 4.7 kΩ (R3) | node `USB_SENSE` → GPIO 4 |
| node `USB_SENSE` | 7.5 kΩ (R4) | GND |

Internal pull-down is enabled on GPIO 4. Firmware threshold: 2550 mV with
50 mV hysteresis. **Status on the bench: not wired yet** — GPIO 4 reads ~0 mV
with USB plugged, so charging is not detected.

**With a boost on the `5V` pin, do not sense that pin** — it stays ~5 V on
battery and firmware would report charging permanently (also disabling
low-battery shutdown). Instead tap the charger input VBUS (IP5306 module
Type-C VBUS or external TP4056 input 5 V) through the same 4.7 kΩ / 7.5 kΩ
divider to GPIO 4; see [`orbit-ip5306-wiring.svg`](orbit-ip5306-wiring.svg).
Firmware `v0.2.7` expects this wiring and sets the low-battery cutoff to
3200 mV; its loaded-voltage gauge runs from 4100 mV (100%) down to the
configured cutoff (0%). On the stock path set `ORBIT_LOW_BATTERY_MV=3700` and
the gauge bottom follows automatically.

### Button (GPIO 5)

| From | Component | To |
|---|---|---|
| GPIO 5 | momentary push-button (SW1) | GND |

Internal pull-up; no external resistor. GPIO 5 is an RTC GPIO so it can wake
from deep sleep.

### Onboard

| Signal | Pin |
|---|---|
| RGB / status LED | GPIO 48 |
| BOOT button | GPIO 0 |
| Reset button | RST |
| USB-C | native USB (GPIO 19/20), 5 V VBUS |

## Pin budget

| GPIO | Use |
|---|---|
| 2 | Battery sense (ADC1) |
| 4 | USB-present sense (ADC1) |
| 5 | Button (RTC, pull-up) |
| 8 | Display RST |
| 9 | Display DC |
| 10 | Display CS |
| 11 | Display SDA / MOSI |
| 12 | Display SCL / SCK |
| 48 | Onboard LED |
| 1, 3, 6, 7 | free (probe with `p` in serial) |

## Bill of materials

| Qty | Part | Value / note |
|---|---|---|
| 1 | ESP32-S3 SuperMini | 4 MB flash, native USB |
| 1 | GC9A01 round LCD module | 240×240, 7-pin SPI, 3.3 V |
| 1 | Li-Po cell | KP 682030, 3.7 V 500 mAh, protected preferred |
| 1 | R1 | 10 kΩ, 1% (battery divider top) |
| 1 | R2 | 10 kΩ, 1% (battery divider bottom) |
| 1 | C1 | 100 nF ceramic (battery sense filter) |
| 1 | R3 | 4.7 kΩ, 1% (USB sense top) |
| 1 | R4 | 7.5 kΩ, 1% (USB sense bottom) |
| 1 | SW1 | momentary push-button |
| — | Wires / header | display + sense taps |

## Power path

```
USB-C 5 V ──► 5V rail ──► ME6217C33 LDO ──► 3V3 rail ──► ESP32-S3 + GC9A01
                ▲                                   
BATTERY+ ──► TP4054 charger ──► cell               
BATTERY+ ──► BAT60B Schottky ──► 5V rail            
```

- There is **no boost converter**. On battery only, the `5V` rail sits at the
  cell voltage minus the BAT60B forward drop (~0.3 V typical).
- The ME6217C33 LDO needs headroom above 3.3 V to stay in regulation. At a
  3.6 V cell the rail is ~3.3 V, already at the dropout edge.
- The TP4054 charges the cell from USB; the board has **no over-discharge
  protection**, so use a protected cell or add a cutoff.

## Why it stops at low battery (backlight only / stuck on “O”)

Symptom: with a ~3.6 V cell the display shows only the backlight or freezes on
the ORBIT splash, while the same board boots normally from USB 5 V.

Likely cause (board-level, not firmware): the LDO is in dropout on battery. The
display backlight and BLE radio current spikes sag `3V3` below the ESP32-S3
brownout threshold, causing a reset loop. The backlight (tied to 3V3) comes on
during each boot attempt, and the splash is painted before the reset, so it
looks like a hang on the first letter “O”. The board may also fail to
enumerate over USB while resetting.

Confirm with a multimeter, not just the ADC:

1. Measure the cell at `BATTERY+`/GND (ideally under load).
2. Measure the `5V` header pin on battery only (expect Vcell − 0.3 V).
3. Measure the `3V3` pin on battery only; if it sags below ~3.1–3.2 V during
   the splash/BLE start, the LDO is the problem.
4. Capture the serial boot log on battery if possible (3V3-only debug probe or
   battery with USB data-only). Look for repeated `ESP-ROM` reset banners
   (`rst:0x...`) or missing `[lcd] GC9A01 ready` / `[ble] advertising`.

Practical workaround and fixes:

- On the stock path, treat ~3.7 V as the usable floor. Firmware `0.2.1`
  defaults to the boosted 5 V path (shutdown at ≤ 3.20 V, gauge 3.2–4.2 V). If
  still running the stock BAT60B + LDO path, set `ORBIT_LOW_BATTERY_MV=3700`
  and use the 3.7–4.2 V gauge instead.
- Add 100–470 µF of bulk capacitance near `3V3`/GND to ride out current spikes.
- Use a protected cell; never let the board run the cell below ~3.5 V.

### Cheap fix (₹50–80): boost the cell to 5 V

A TPS63020 buck-boost is overkill for this build. The cheapest practical fix is
a commodity **MT3608 (or SX1308 / FP6291) boost module**, set to ~5.2 V, feeding
the board's `5V` pin through a Schottky diode. The onboard ME6217C33 LDO then
makes 3.3 V from ~5.0 V down to a ~3.0 V cell.

```
Cell B+ ──► MT3608 IN+        MT3608 OUT+ ──► SS34 ──► board 5V pin
Cell B− ──► MT3608 IN−        MT3608 OUT− ──► GND
```

- Set the module to **5.2 V at OUT+** (measured with a multimeter) *before*
  connecting the board. After the SS34/1N5819 drop the `5V` pin sees ~4.9–5.0 V,
  which is also below USB 5 V, so USB wins and the boost cannot back-feed the
  USB host.
- The diode is not optional: without it, the boost and USB VBUS are tied
  together and the boost can push current into the USB port.
- Add **100 µF at the boost input and 100 µF at the output**. The boost is a
  switcher; keep it and its inductor away from the GPIO 2 divider and the
  display ribbon, or the battery ADC spread will grow.
- MT3608 has ~1–2 mA quiescent current even in ESP32 deep sleep. Add a small
  slide switch in the cell line (or use the module's EN pin) for storage.
- Efficiency is roughly 60% end-to-end (boost ~85–90% × LDO 3.3/5.0), so
  runtime drops ~30–40% versus a direct 3.3 V supply. Still fine for a ride;
  the cell just needs charging sooner.

**Important USB-sense change:** with a boost on the `5V` pin, that pin is ~5 V
on battery too, so the existing `5V → 4.7 kΩ → GPIO 4` divider would report
"USB present" all the time. Since the GPIO 4 divider is not wired yet, tap it
from the **USB-C VBUS pad/pin at the connector** instead (the boost is blocked
by its diode, so that point is 0 V on battery). Keep 4.7 kΩ/7.5 kΩ and the
2550 mV threshold. If that pad is hard to reach, disable charging detection
with `-DORBIT_CHARGE_SENSE_PIN=-1`; the battery gauge still works.

### Other options under ₹150

| Option | Approx. cost | Notes |
|---|---|---|
| MT3608 / SX1308 / FP6291 boost to 5 V + SS34 | ₹40–80 | **Recommended.** Easy, in stock everywhere, uses the onboard LDO. |
| MC34063 SEPIC to 3.3 V | ₹30–50 in parts | Cheapest and ~70% efficient (no double conversion), but you build it: 220 µH inductor, Schottky, caps, two resistors. Noisy; add LC filtering. |
| SY7088 buck-boost module to 3.3 V | ₹80–120 | Direct 3.3 V, best efficiency, but availability in India is hit-or-miss. |
| 134N3P power-bank module (charge + 5 V boost) | ₹40–70 | All-in-one, but its charge current is often ~1 A — too high for a 500 mAh cell unless you verify/limit it. |
| IP5306 module | ₹120–180 | Integrated charge + 5 V boost + fuel LEDs, over budget; charge current too high for 500 mAh and low-load auto-off can cut the board off. |

Avoid **XL6009 / LM2577** (boost only) and **LM2596** (buck only): neither can
hold 3.3 V across a 3.0–4.2 V cell. A 2-cell pack would need a different
charger/balancer and is not cheaper.

A proper 1S buck-boost (TPS63020, or a cheap SY7088 module) feeding 3.3 V is
still the best electrical solution if you can find one in budget; verify the
board's BAT60B drop and LDO on the actual clone — some clones have a much
larger drop or a weak LDO.

### Runtime expectations (500 mAh cell, ~1 h now)

Measured screen-on on the stock path is **~1 h**, which implies an average
load of roughly **225 mA** at 3.3 V (250 mAh usable × 90% / 1 h) — much higher
than the earlier 130 mA estimate. The stock path stops at ~3.7 V, so only about
half of the cell capacity is used. A boost to 5 V recovers the other half, but
the extra conversion spends most of it again:

| Supply | Usable cell | End-to-end efficiency | Estimated screen-on |
|---|---|---|---|
| Stock (BAT60 + LDO), cutoff ~3.7 V | ~250 mAh | ~90% | **1 h** (measured) |
| Boost to 5 V + onboard LDO (MT3608 or IP5306) | ~450 mAh | ~55–60% | ~1 h 10 min |
| Buck-boost direct to 3.3 V (SY7088 / TPS63020) | ~450 mAh | ~85–88% | ~1 h 40 – 1 h 45 |
| 1000 mAh cell + stock path | ~500 mAh | ~90% | ~2 h |

So the IP5306 / MT3608 route buys only **~10 minutes**: the extra 3.7→3.0 V
cell range is mostly lost in the boost plus LDO. A direct 3.3 V buck-boost or a
larger cell is needed for a real gain.

IP5306-specific caveats for this load:

- Its **low-load auto-off** cuts the output when the load stays below ~45 mA
  for ~30 s. Deep sleep or a heavily dimmed backlight can trip it, and the
  module's own button — not the Orbit button — is needed to turn it back on.
- Its charger is rated up to ~2.1 A, far too much for a 500 mAh cell; keep
  using the board's TP4054 and use the IP5306 only as a boost, if at all.
- It is a 5 V-only output, so the USB-sense divider must still move to the
  USB-C VBUS pad as described above.

Cheaper ways to add screen-on time without changing the converter:

- **PWM the backlight** (`BLK` on a free GPIO instead of 3V3). The backlight is
  the largest single load on a 225 mA budget; dimming it to ~50% is the biggest
  firmware-accessible saving (~25–30 min for ₹0, plus more at lower duty).
  Wiring `BLK` to a free GPIO (1, 3, 6 or 7) is required; firmware support can
  be added once that mod is done.
- **Firmware 0.2.1 power tuning (free):** 80 MHz CPU, 20 MHz panel SPI,
  -12 dBm BLE TX, 500–1000 ms advertising, requested 100–200 ms connection
  interval, graceful low-battery shutdown and gauge mapped to the configured
  3.2–4.2 V (boost) or 3.7–4.2 V (stock) path. This
  lowers average/peak current (rough ballpark 10–20%, more while idle/disconnected)
  but cannot halve a panel+backlight-dominated load; expect roughly 1 h 10 –
  1 h 15 on the stock path — verify with a meter. The Android app's
  `CONNECTION_PRIORITY_HIGH` request can still override the connection-interval
  hint unless changed to BALANCED/LOW_POWER.
- **Use a larger cell** (e.g. 1000–1200 mAh). This is the simplest way to
  double runtime and costs less than a good buck-boost module.

## Bench verification log

- 2026-12-22, USB powered: `[lcd] GC9A01 ready`, `[ble] advertising as
  Orbit-ADB9`, `[bat]` on USB occasionally rejected (`spread 137 mV`, pin
  2059 mV) — USB/charger noise on the sense node; `p` probe shows GPIO2
  ~2130 mV avg. Battery reading is stable on battery (see firmware README).
- GPIO 4 USB sense divider still unwired: `usb=7 mV`, probe `GPIO4: 0 mV`.
