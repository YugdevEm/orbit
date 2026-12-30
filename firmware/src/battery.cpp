#include "battery.h"

#include <Arduino.h>

#ifndef ORBIT_BATTERY_ADC_PIN
#define ORBIT_BATTERY_ADC_PIN 2
#endif

#ifndef ORBIT_BATTERY_DIVIDER
#define ORBIT_BATTERY_DIVIDER 2.0f
#endif

// Gauge endpoints. FULL_MV is the loaded voltage of a freshly charged cell
// under the display + BLE load (a rested 4.2 V cell sags to about 4.1 V).
// EMPTY_MV follows the low-battery cutoff so the gauge reaches 0% when the
// configured power path shuts down (3.2 V boosted, 3.7 V stock BAT60B+LDO).
#ifndef ORBIT_BATTERY_FULL_MV
#define ORBIT_BATTERY_FULL_MV 4100
#endif

#ifndef ORBIT_BATTERY_EMPTY_MV
#ifdef ORBIT_LOW_BATTERY_MV
#define ORBIT_BATTERY_EMPTY_MV ORBIT_LOW_BATTERY_MV
#else
#define ORBIT_BATTERY_EMPTY_MV 3200
#endif
#endif

// Optional ADC/divider calibration offset in millivolts, applied after the
// divider scaling. Keep 0 unless a multimeter comparison shows a fixed error.
#ifndef ORBIT_BATTERY_CAL_MV
#define ORBIT_BATTERY_CAL_MV 0
#endif

// Charging/USB presence sense. Feed the charger input VBUS (power-bank
// module Type-C VBUS or external TP4056 input 5V) through a 4.7 kΩ / 7.5 kΩ
// divider into GPIO4 (the internal pull-down keeps an unwired pin at 0).
// 5 V reads ~3.0 V; with a boost on the board 5V pin, do NOT sense that pin
// because it stays near 5 V on battery. Set the pin to -1 to disable.
#ifndef ORBIT_CHARGE_SENSE_PIN
#define ORBIT_CHARGE_SENSE_PIN 4
#endif

#ifndef ORBIT_CHARGE_SENSE_MV
#define ORBIT_CHARGE_SENSE_MV 2550
#endif

namespace orbit::battery {
namespace {

constexpr int8_t PIN = ORBIT_BATTERY_ADC_PIN;
constexpr float DIVIDER = ORBIT_BATTERY_DIVIDER;
constexpr uint16_t FULL_MV = ORBIT_BATTERY_FULL_MV;
constexpr uint16_t EMPTY_MV = ORBIT_BATTERY_EMPTY_MV;
constexpr int32_t CAL_MV = ORBIT_BATTERY_CAL_MV;
static_assert(FULL_MV > EMPTY_MV, "ORBIT_BATTERY_FULL_MV must exceed EMPTY_MV");
constexpr uint32_t SAMPLE_MS = 5000;
constexpr uint32_t LOG_MS = 60000;
constexpr uint16_t MIN_BATTERY_MV = 2500;
constexpr uint16_t MAX_BATTERY_MV = 4350;
constexpr uint16_t MAX_SAMPLE_SPREAD_MV = 120;

// One ADC window per SAMPLE_MS: SAMPLE_COUNT reads spaced SAMPLE_GAP_MS apart
// (~0.4 s) so a window spans several display frames and BLE events instead of
// aliasing them into a single microsecond burst. The SAMPLE_TRIM lowest and
// highest readings are dropped before averaging; the spread of the remaining
// middle readings is the stability check.
constexpr uint8_t SAMPLE_COUNT = 17;
constexpr uint8_t SAMPLE_TRIM = 4;
constexpr uint32_t SAMPLE_GAP_MS = 25;

constexpr int8_t CHARGE_PIN = ORBIT_CHARGE_SENSE_PIN;
constexpr uint16_t CHARGE_PRESENT_MV = ORBIT_CHARGE_SENSE_MV;
constexpr uint16_t CHARGE_ABSENT_MV = ORBIT_CHARGE_SENSE_MV - 50;
// The USB-sense divider is only used for the charging UI/STATUS bit; 1 s polls
// are plenty and save ADC/calibration work compared with the old 200 ms rate.
constexpr uint32_t CHARGE_POLL_MS = 1000;

struct Point {
    uint16_t permille;
    uint8_t pct;
};

// Loaded-voltage discharge curve for a small 1S Li-Po supplying the display
// and BLE radio. Values are permille of [EMPTY_MV, FULL_MV]. A rested-voltage
// table made the top of the gauge far too steep: a full cell sagging to
// 4.08 V under load read 80%, and relaxing to 3.90 V read 50% within minutes
// even though most of the capacity was still available. The loaded curve
// keeps 4.08 V near 100%, 3.90 V near 85%, and 3.70 V near 52% for the
// default 4.10-3.20 V usable range.
constexpr Point CURVE[] = {
    {1000, 100}, {944, 98}, {889, 94}, {833, 90}, {778, 85}, {722, 78},
    {667, 70},   {611, 61}, {556, 52}, {500, 42}, {444, 32}, {389, 23},
    {333, 15},   {278, 9},  {222, 5},  {167, 2},  {111, 1},  {0, 0},
};

bool sampled = false;
uint16_t sampleBuf[SAMPLE_COUNT];
uint8_t sampleIndex = 0;
bool sampleWindowOpen = false;
uint32_t lastSampleStepMs = 0;
bool validState = false;
uint8_t percentState = 0;
uint16_t millivoltsState = 0;
uint32_t lastSampleMs = 0;
uint32_t lastLogMs = 0;
bool loggedOnce = false;
bool loggedValid = false;
uint8_t loggedPercent = 0xFF;

bool usbPolled = false;
uint32_t lastUsbPollMs = 0;
uint16_t usbMillivoltsState = 0;
bool usbPresent = false;
bool chargeState = false;
bool loggedCharge = false;
bool testChargingState = false;

uint8_t percentFor(uint16_t mv) {
    if (mv >= FULL_MV) return 100;
    if (mv <= EMPTY_MV) return 0;
    const uint32_t permille =
        (static_cast<uint32_t>(mv - EMPTY_MV) * 1000u) /
        static_cast<uint32_t>(FULL_MV - EMPTY_MV);
    constexpr size_t count = sizeof(CURVE) / sizeof(CURVE[0]);
    for (size_t i = 1; i < count; ++i) {
        if (permille >= CURVE[i].permille) {
            const Point hi = CURVE[i - 1];
            const Point lo = CURVE[i];
            const uint32_t spanPm = hi.permille - lo.permille;
            const uint32_t spanPct = hi.pct - lo.pct;
            return static_cast<uint8_t>(
                lo.pct + ((permille - lo.permille) * spanPct) / spanPm);
        }
    }
    return 0;
}

void pollUsb(uint32_t now) {
#if ORBIT_CHARGE_SENSE_PIN >= 0
    if (usbPolled && now - lastUsbPollMs < CHARGE_POLL_MS) return;
    usbPolled = true;
    lastUsbPollMs = now;

    uint32_t sum = 0;
    for (int i = 0; i < 4; ++i) {
        sum += static_cast<uint16_t>(analogReadMilliVolts(CHARGE_PIN));
    }
    const uint16_t mv = static_cast<uint16_t>(sum / 4);
    usbMillivoltsState = mv;
    // Hysteresis keeps a noisy USB cable or battery sag from flickering.
    usbPresent = usbPresent ? (mv >= CHARGE_ABSENT_MV)
                            : (mv >= CHARGE_PRESENT_MV);
#else
    (void)now;
#endif
}

void updateChargeLog() {
    const bool next = usbPresent && validState;
    if (next == chargeState && loggedCharge) return;
    const bool changed = next != chargeState;
    chargeState = next;
    loggedCharge = true;
    if (changed || chargeState) {
        Serial.printf("[bat] charging=%u (usb %u mV, battery %u mV)\n",
                      chargeState ? 1 : 0,
                      static_cast<unsigned>(usbMillivoltsState),
                      static_cast<unsigned>(millivoltsState));
    }
}

}  // namespace

void begin() {
#if ORBIT_BATTERY_ADC_PIN >= 0
    pinMode(PIN, INPUT);
    analogReadResolution(12);
    analogSetPinAttenuation(PIN, ADC_11db);
    Serial.printf("[bat] ADC GPIO%d, divider %.2f:1 (max %.2f V at battery)\n",
                  static_cast<int>(PIN), DIVIDER, 3.3f * DIVIDER);
#else
    Serial.println("[bat] disabled (ORBIT_BATTERY_ADC_PIN < 0)");
#endif

#if ORBIT_CHARGE_SENSE_PIN >= 0
    // The internal pull-down keeps an unwired sense pin at 0 V instead of
    // letting a floating input trip the threshold.
    pinMode(CHARGE_PIN, INPUT_PULLDOWN);
    analogSetPinAttenuation(CHARGE_PIN, ADC_11db);
    Serial.printf("[bat] charge sense GPIO%d, threshold %u mV\n",
                  static_cast<int>(CHARGE_PIN),
                  static_cast<unsigned>(CHARGE_PRESENT_MV));
#else
    Serial.println("[bat] charge sense disabled");
#endif
}

void update(uint32_t now) {
    pollUsb(now);
#if ORBIT_BATTERY_ADC_PIN >= 0
    if (!sampleWindowOpen && sampled && now - lastSampleMs < SAMPLE_MS) {
        updateChargeLog();
        return;
    }
    if (!sampleWindowOpen) {
        lastSampleMs = now;
        lastSampleStepMs = now;
        sampled = true;
        sampleWindowOpen = true;
        sampleIndex = 0;
    }
    if (now - lastSampleStepMs < SAMPLE_GAP_MS) {
        updateChargeLog();
        return;
    }
    lastSampleStepMs = now;
    sampleBuf[sampleIndex++] =
        static_cast<uint16_t>(analogReadMilliVolts(PIN));
    if (sampleIndex < SAMPLE_COUNT) {
        updateChargeLog();
        return;
    }
    sampleWindowOpen = false;

    // Sort the window, then average the middle readings so isolated load
    // spikes or ADC outliers cannot drag the result.
    for (uint8_t i = 1; i < SAMPLE_COUNT; ++i) {
        const uint16_t key = sampleBuf[i];
        uint8_t j = i;
        while (j > 0 && sampleBuf[j - 1] > key) {
            sampleBuf[j] = sampleBuf[j - 1];
            --j;
        }
        sampleBuf[j] = key;
    }
    constexpr uint8_t lo = SAMPLE_TRIM;
    constexpr uint8_t hi = SAMPLE_COUNT - SAMPLE_TRIM;
    const uint16_t spreadMv = sampleBuf[hi - 1] - sampleBuf[lo];
    uint32_t sum = 0;
    for (uint8_t i = lo; i < hi; ++i) sum += sampleBuf[i];
    const uint16_t pinMv = static_cast<uint16_t>(sum / (hi - lo));
    const uint16_t batteryMv =
        static_cast<uint16_t>(static_cast<float>(pinMv) * DIVIDER + 0.5f);
    const int32_t calibratedMv = static_cast<int32_t>(batteryMv) + CAL_MV;
    const bool stable = spreadMv <= MAX_SAMPLE_SPREAD_MV;
    const bool ok = stable && calibratedMv >= MIN_BATTERY_MV &&
                    calibratedMv <= MAX_BATTERY_MV;

    validState = ok;
    if (ok) {
        const uint16_t smoothedTarget =
            static_cast<uint16_t>(calibratedMv);
        // Smooth over ~40 s (7:1 at one window per 5 s) so load transients and
        // surface-charge relaxation do not make the percentage jump suddenly.
        if (millivoltsState == 0) {
            millivoltsState = smoothedTarget;
        } else {
            millivoltsState = static_cast<uint16_t>(
                (static_cast<uint32_t>(millivoltsState) * 7 +
                 smoothedTarget + 4) / 8);
        }
        percentState = percentFor(millivoltsState);
    } else {
        percentState = 0;
    }

    if (!loggedOnce || validState != loggedValid || percentState != loggedPercent ||
        now - lastLogMs >= LOG_MS) {
        loggedOnce = true;
        loggedValid = validState;
        loggedPercent = percentState;
        lastLogMs = now;
        if (validState) {
            Serial.printf("[bat] %u.%02u V %u%% (pin %u mV, spread %u mV)\n",
                          static_cast<unsigned>(millivoltsState / 1000),
                          static_cast<unsigned>((millivoltsState % 1000) / 10),
                          static_cast<unsigned>(percentState),
                          static_cast<unsigned>(pinMv),
                          static_cast<unsigned>(spreadMv));
        } else {
            Serial.printf("[bat] no valid battery: %u mV pin, %u mV battery, "
                          "spread %u mV\n",
                          static_cast<unsigned>(pinMv),
                          static_cast<unsigned>(batteryMv),
                          static_cast<unsigned>(spreadMv));
        }
    }
#else
    (void)now;
#endif
    updateChargeLog();
}

bool valid() { return validState; }
uint8_t percent() { return percentState; }
uint16_t millivolts() { return millivoltsState; }
uint16_t usbMillivolts() { return usbMillivoltsState; }
void setTestCharging(bool enabled) {
    testChargingState = enabled;
    Serial.printf("[bat] test charging=%u\n", enabled ? 1 : 0);
}
bool charging() { return chargeState || testChargingState; }

}  // namespace orbit::battery
