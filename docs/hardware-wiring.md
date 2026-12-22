# Orbit hardware wiring

Full net-label schematic: [`orbit-schematic.svg`](orbit-schematic.svg) (open in
a browser or viewer). This page is the connection table, bill of materials and
the low-battery boot-failure notes that go with it.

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

Internal pull-down is enabled on GPIO 4. On USB 5 V the node is ~2.9 V; on
battery the `5V` rail is Vcell − ~0.3 V, giving ~2.3 V. Firmware threshold:
2550 mV with 50 mV hysteresis. **Status on the bench: not wired yet** — GPIO 4
reads ~0 mV with USB plugged, so charging is not detected.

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

- Treat ~3.7 V as the usable floor for now (the 1S curve calls 3.7 V ≈ 50%,
  but the board will not run reliably there); charge before riding below that.
- Add 100–470 µF of bulk capacitance near `3V3`/GND to ride out current spikes.
- Use a protected cell; never let the board run the cell below ~3.5 V.
- Proper fix: a 1S buck-boost (e.g. TPS63020) feeding 3V3 (or 5V) to hold
  regulation down to ~3.0 V cell. Verify the board's BAT60B drop and LDO on
  the actual clone — some clones have a much larger drop or a weak LDO.

## Bench verification log

- 2026-12-22, USB powered: `[lcd] GC9A01 ready`, `[ble] advertising as
  Orbit-ADB9`, `[bat]` on USB occasionally rejected (`spread 137 mV`, pin
  2059 mV) — USB/charger noise on the sense node; `p` probe shows GPIO2
  ~2130 mV avg. Battery reading is stable on battery (see firmware README).
- GPIO 4 USB sense divider still unwired: `usb=7 mV`, probe `GPIO4: 0 mV`.
