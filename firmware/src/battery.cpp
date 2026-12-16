#include "battery.h"

#include <Arduino.h>

#ifndef ORBIT_BATTERY_ADC_PIN
#define ORBIT_BATTERY_ADC_PIN 1
#endif

#ifndef ORBIT_BATTERY_DIVIDER
#define ORBIT_BATTERY_DIVIDER 2.0f
#endif

namespace orbit::battery {
namespace {

constexpr int8_t PIN = ORBIT_BATTERY_ADC_PIN;
constexpr float DIVIDER = ORBIT_BATTERY_DIVIDER;
constexpr uint32_t SAMPLE_MS = 5000;
constexpr uint32_t LOG_MS = 60000;
constexpr uint16_t MIN_BATTERY_MV = 2500;
constexpr uint16_t MAX_BATTERY_MV = 4350;
constexpr uint16_t MAX_SAMPLE_SPREAD_MV = 120;

struct Point {
    uint16_t mv;
    uint8_t pct;
};

// Typical 1S Li-ion discharge curve. 4.2 V = full, 3.0 V = empty.
constexpr Point CURVE[] = {
    {4200, 100}, {4100, 90}, {4000, 80}, {3900, 70}, {3800, 60},
    {3700, 50},  {3600, 40}, {3500, 30}, {3400, 20}, {3300, 10},
    {3200, 5},   {3000, 0},
};

bool sampled = false;
bool validState = false;
uint8_t percentState = 0;
uint16_t millivoltsState = 0;
uint32_t lastSampleMs = 0;
uint32_t lastLogMs = 0;
bool loggedOnce = false;
bool loggedValid = false;
uint8_t loggedPercent = 0xFF;

uint8_t percentFor(uint16_t mv) {
    if (mv >= CURVE[0].mv) return 100;
    constexpr size_t count = sizeof(CURVE) / sizeof(CURVE[0]);
    for (size_t i = 1; i < count; ++i) {
        if (mv >= CURVE[i].mv) {
            const Point hi = CURVE[i - 1];
            const Point lo = CURVE[i];
            const uint32_t spanMv = hi.mv - lo.mv;
            const uint32_t spanPct = hi.pct - lo.pct;
            return static_cast<uint8_t>(
                lo.pct + ((static_cast<uint32_t>(mv - lo.mv) * spanPct) / spanMv));
        }
    }
    return 0;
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
}

void update(uint32_t now) {
#if ORBIT_BATTERY_ADC_PIN >= 0
    if (sampled && now - lastSampleMs < SAMPLE_MS) return;
    lastSampleMs = now;
    sampled = true;

    uint32_t sum = 0;
    uint16_t minMv = 0xFFFF;
    uint16_t maxMv = 0;
    for (int i = 0; i < 8; ++i) {
        const uint16_t mv = static_cast<uint16_t>(analogReadMilliVolts(PIN));
        sum += mv;
        if (mv < minMv) minMv = mv;
        if (mv > maxMv) maxMv = mv;
    }
    const uint16_t pinMv = static_cast<uint16_t>(sum / 8);
    const uint16_t batteryMv =
        static_cast<uint16_t>(static_cast<float>(pinMv) * DIVIDER + 0.5f);
    const bool stable = (maxMv - minMv) <= MAX_SAMPLE_SPREAD_MV;
    const bool ok = stable && batteryMv >= MIN_BATTERY_MV &&
                    batteryMv <= MAX_BATTERY_MV;

    validState = ok;
    if (ok) {
        // Smooth the displayed voltage so the percentage does not flicker
        // between adjacent curve points while the phone and panel draw.
        if (millivoltsState == 0) {
            millivoltsState = batteryMv;
        } else {
            millivoltsState = static_cast<uint16_t>(
                (static_cast<uint32_t>(millivoltsState) * 3 + batteryMv) / 4);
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
                          static_cast<unsigned>(maxMv - minMv));
        } else {
            Serial.printf("[bat] no valid battery: %u mV pin, %u mV battery, "
                          "spread %u mV\n",
                          static_cast<unsigned>(pinMv),
                          static_cast<unsigned>(batteryMv),
                          static_cast<unsigned>(maxMv - minMv));
        }
    }
#else
    (void)now;
#endif
}

bool valid() { return validState; }
uint8_t percent() { return percentState; }
uint16_t millivolts() { return millivoltsState; }

}  // namespace orbit::battery
