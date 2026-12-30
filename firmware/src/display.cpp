// GC9A01 240x240 render (step 4).
//
// The panel is a 7-pin SPI module wired to the SuperMini as documented in
// README.md. Nothing here talks to BLE directly: the callbacks only set the
// request flags below and loop() draws them, so an SPI flush never runs on the
// BLE host task.
//
// Screen coordinates: +x right, +y down, so a positive rotation is clockwise
// and 0 degrees points up.

#include "display.h"

#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <math.h>
#include <string.h>

#include "battery.h"
#include "orbit_protocol.h"

namespace orbit::display {
namespace {

// Wiring: GC9A01 -> ESP32-S3 SuperMini (see README).
constexpr int8_t PIN_SCLK = 12;
constexpr int8_t PIN_MOSI = 11;
constexpr int8_t PIN_CS = 10;
constexpr int8_t PIN_DC = 9;
constexpr int8_t PIN_RST = 8;

#ifndef ORBIT_DISPLAY_SPI_HZ
// 20 MHz halves the panel's peak SPI current versus 40 MHz while still
// refreshing a full frame in well under 100 ms. Override in platformio.ini.
#define ORBIT_DISPLAY_SPI_HZ 20000000
#endif

constexpr uint16_t COLOR_BG = 0x0000;
constexpr uint16_t COLOR_INK = 0xFD20;  // Orbit amber
constexpr uint16_t COLOR_GLYPH = COLOR_INK;  // maneuver arrow (amber)
constexpr uint16_t COLOR_TEXT = 0xFFFF;
constexpr uint16_t COLOR_DIM = 0x7BEF;
constexpr uint16_t COLOR_LINK = 0x07E0;
constexpr uint16_t COLOR_WARN = 0xFA20;
constexpr uint16_t COLOR_BAD = 0xF800;
constexpr uint16_t COLOR_CHARGE = 0x07E0;  // charging icon / sparkle green
constexpr uint16_t COLOR_WAVE = 0x9FF3;    // pale mint for water/star highlights

constexpr int16_t CENTER_X = 120;
constexpr int16_t CENTER_Y = 97;
constexpr int16_t RING_R = 119;

// Shrink the maneuver glyph around its centre. The 240 px round panel leaves
// little room between the ETA, icon, direction label and distance; scaling
// and nudging the glyph gives clear margins above and below the icon.
constexpr float GLYPH_SCALE = 0.72f;

// Navigation text rows with clear breathing room above and below each line:
// glyph -> label (9 px), label -> distance (12 px), distance -> road (8 px).
constexpr int16_t TURN_LABEL_Y = 152;
constexpr int16_t DISTANCE_Y = 180;
constexpr int16_t DISTANCE_MAX_W = 152;
// Small dim road-name line below the distance. At 1x on this round panel the
// safe width is 17 chars (102 px), inside the battery ring at the bottom.
constexpr int16_t ROAD_Y = 212;
constexpr size_t ROAD_MAX_CHARS = 17;

// Used only when the phone cannot tell which way a U-turn bends (generic
// 0x08): India drives on the left, so exits peel left and U-turns bend right.
// Explicit 0x17/0x18 codes override this. Set false for right-hand traffic.
constexpr bool LEFT_HAND_TRAFFIC = true;

Arduino_DataBus* bus = nullptr;
Arduino_GFX* gfx = nullptr;
bool ready = false;

// Requests written by the BLE host task, consumed by loop().
volatile bool navPending = false;
volatile bool idlePending = false;
volatile uint8_t reqManeuver = 0;
volatile uint16_t reqDistance = orbit::UNKNOWN;
volatile uint16_t reqEta = orbit::UNKNOWN;
volatile bool linkUp = false;
volatile bool previewOverride = false;

// APP state request (recording on/off + active Maps journey), copied under a lock.
portMUX_TYPE appMux = portMUX_INITIALIZER_UNLOCKED;
volatile bool appPending = false;
volatile bool reqRecording = false;
volatile bool reqJourneyActive = false;

// TIME request (phone wall clock), copied under a lock.
portMUX_TYPE timeMux = portMUX_INITIALIZER_UNLOCKED;
volatile bool timePending = false;
volatile uint32_t reqEpochSeconds = 0;
volatile int16_t reqTzOffsetMinutes = 0;

// Local clock. `clockMode` is the user's screen choice; `clockSynced` says
// whether the phone has ever supplied wall-clock time.
bool clockMode = false;
bool clockSynced = false;
uint32_t clockEpochAtSync = 0;
uint32_t clockSyncMs = 0;
int16_t clockTzOffsetMinutes = 0;
// Last clock text painted on the glass, so the once-per-second update only
// repaints digits that actually changed instead of blanking the time band.
char clockDrawnTime[9] = {0};
char clockDrawnMeridiem[3] = {0};
bool clockTextValid = false;

// Call overlay request, written by the BLE host task and copied under a lock.
portMUX_TYPE callMux = portMUX_INITIALIZER_UNLOCKED;
volatile bool callPending = false;
volatile uint8_t reqCallType = 0;
char reqCallLabel[17] = {0};

// ROAD request (road name for the current instruction), copied under a lock.
portMUX_TYPE roadMux = portMUX_INITIALIZER_UNLOCKED;
volatile bool roadPending = false;
char reqRoadLabel[orbit::ROAD_LABEL_MAX + 1] = {0};

// What is currently on the glass (loop task only).
enum class Screen : uint8_t {
    NONE,
    SPLASH,
    WAITING,
    START_RECORDING,
    START_JOURNEY,
    JOURNEY_WAITING,
    NAV,
    CALL,
    CLOCK,
    CHARGING,
};
Screen drawnScreen = Screen::NONE;
const char* splashVersion = nullptr;
uint8_t drawnManeuver = 0xFF;
uint16_t drawnDistance = 0xFFFF;
uint16_t drawnEta = 0xFFFF;
uint8_t drawnCallState = 0;
char drawnCallLabel[17] = {0};
bool drawnLink = false;
bool batteryValid = false;
uint8_t batteryPercent = 0;
bool batteryCharging = false;
bool drawnBatteryValid = false;
uint8_t drawnBatteryPercent = 0;
bool drawnBatteryCharging = false;
bool chargePrevious = false;
uint32_t chargeScreenUntilMs = 0;
uint32_t chargeAnimNextMs = 0;
bool appKnown = false;
bool recording = false;
bool journeyActive = false;
bool haveNav = false;
bool idleSeen = false;
uint8_t navManeuver = 0;
uint16_t navDistance = orbit::UNKNOWN;
uint16_t navEta = orbit::UNKNOWN;
char navRoad[orbit::ROAD_LABEL_MAX + 1] = {0};
uint32_t splashStartMs = 0;
uint32_t splashNextMs = 0;
uint8_t callState = 0;
char callLabel[17] = {0};
uint32_t drawnClockSecond = 0xFFFFFFFF;
bool drawnClockSynced = false;

constexpr uint32_t SPLASH_MS = 3000;
constexpr uint32_t SPLASH_LETTER_MS = 160;
constexpr uint32_t SPLASH_FRAME_MS = 100;
constexpr uint32_t SPLASH_ANIM_MS = 1200;
constexpr uint32_t SPLASH_VERSION_MS = 1100;
constexpr uint8_t SPLASH_LOGO_LEN = 5;

constexpr uint32_t CHARGE_SCREEN_MS = 3000;
constexpr uint32_t CHARGE_ANIM_MS = 40;

// Incremental splash state (0 = not drawn, 1 = fresh white, 2 = amber).
uint8_t splashLetterState[SPLASH_LOGO_LEN] = {0};
uint8_t splashSweepWidth = 0;
bool splashVersionDrawn = false;

struct Pt {
    float x;
    float y;
};

Pt rotate(Pt p, float deg) {
    const float rad = deg * 3.14159265f / 180.0f;
    const float c = cosf(rad);
    const float s = sinf(rad);
    return {p.x * c - p.y * s, p.x * s + p.y * c};
}

// Local glyph coordinates (origin = centre of the icon) -> screen pixels.
Pt at(Pt p) {
    return {p.x * GLYPH_SCALE + CENTER_X, p.y * GLYPH_SCALE + CENTER_Y};
}
Pt atRot(float x, float y, float deg) { return at(rotate({x, y}, deg)); }

void drawCenteredText(const char* text, int16_t y, uint8_t size, uint16_t color) {
    const int16_t width = static_cast<int16_t>(strlen(text)) * 6 * size;
    gfx->setTextSize(size);
    gfx->setTextColor(color, COLOR_BG);
    gfx->setCursor((240 - width) / 2, y);
    gfx->print(text);
}

uint16_t batteryRingColor(uint8_t percent) {
    if (percent < 25) return COLOR_BAD;
    if (percent <= 70) return COLOR_WARN;
    return COLOR_LINK;
}

// Bright dots flowing clockwise along the filled part of the battery ring
// while charging. They stay inside the ring band that drawRing() clears, so
// the animation can repaint without touching labels or glyphs.
void drawChargeSparkles(uint8_t percent, uint32_t now) {
    const float filled =
        6.28318530718f * static_cast<float>(percent) / 100.0f;
    constexpr int STREAMS = 5;
    constexpr float SPEED = 0.00032f;  // ~3.1 s per revolution
    const float radius = static_cast<float>(RING_R - 2);
    for (int k = 0; k < STREAMS; ++k) {
        const float phase =
            fmodf(static_cast<float>(now) * SPEED +
                      static_cast<float>(k) / static_cast<float>(STREAMS),
                  1.0f);
        for (int trail = 0; trail < 3; ++trail) {
            const float p = phase - static_cast<float>(trail) * 0.018f;
            if (p < 0.0f) continue;
            const float angle = p * filled;
            const int16_t x = static_cast<int16_t>(
                lroundf(CENTER_X + sinf(angle) * radius));
            const int16_t y = static_cast<int16_t>(
                lroundf(120.0f - cosf(angle) * radius));
            if (trail == 0) {
                const float pulse = 0.5f + 0.5f * sinf(
                    static_cast<float>(now) * 0.016f + static_cast<float>(k) * 1.9f);
                gfx->fillCircle(x, y, pulse > 0.58f ? 2 : 1, COLOR_TEXT);
            } else {
                gfx->fillCircle(x, y, 1, COLOR_CHARGE);
            }
        }
    }
}

// Battery percentage ring: starts at 12 o'clock and fills clockwise. The
// unfilled part is the black gap; 100% closes the circle. Unknown battery
// clears the ring instead of inventing a level. While charging, white
// sparkles flow clockwise over the filled arc. The badge is repainted after
// the ring clear because its top corners sit close to the ring band.
void drawBatteryBadge();

// Erase the whole ring band. Drawing five 1-px outline circles left raster
// holes between the outlines, so old arc pixels survived when the battery
// percentage dropped and looked like stray colour past the new fill end.
// Clearing row-by-row between an inner and outer radius guarantees every
// pixel written by the arc/sparkle brushes is erased.
void clearRingBand() {
    constexpr int16_t CY = 120;
    constexpr int16_t R_IN = RING_R - 5;  // inner edge, clears the badge corners too
    constexpr int16_t R_OUT = RING_R + 2;
    constexpr float in2 = static_cast<float>(R_IN) * R_IN;
    constexpr float out2 = static_cast<float>(R_OUT) * R_OUT;
    for (int16_t dy = -R_OUT; dy <= R_OUT; ++dy) {
        const int16_t y = CY + dy;
        if (y < 0 || y >= 240) continue;
        const float dy2 = static_cast<float>(dy) * dy;
        if (dy2 > out2) continue;
        const int16_t xo = static_cast<int16_t>(floorf(sqrtf(out2 - dy2)));
        if (xo <= 0) continue;
        int16_t segments[2][2];
        uint8_t segCount = 0;
        if (dy2 < in2) {
            const int16_t xi =
                static_cast<int16_t>(ceilf(sqrtf(in2 - dy2)));
            if (xi > xo) continue;
            segments[segCount][0] = static_cast<int16_t>(CENTER_X - xo);
            segments[segCount][1] = static_cast<int16_t>(CENTER_X - xi);
            ++segCount;
            segments[segCount][0] = static_cast<int16_t>(CENTER_X + xi);
            segments[segCount][1] = static_cast<int16_t>(CENTER_X + xo);
            ++segCount;
        } else {
            segments[segCount][0] = static_cast<int16_t>(CENTER_X - xo);
            segments[segCount][1] = static_cast<int16_t>(CENTER_X + xo);
            ++segCount;
        }
        for (uint8_t s = 0; s < segCount; ++s) {
            int16_t x0 = segments[s][0];
            int16_t x1 = segments[s][1];
            if (x1 < 0 || x0 >= 240) continue;
            if (x0 < 0) x0 = 0;
            if (x1 > 239) x1 = 239;
            gfx->fillRect(x0, y, x1 - x0 + 1, 1, COLOR_BG);
        }
    }
}

void drawRing(uint32_t now) {
    clearRingBand();
    if (batteryValid && batteryPercent != 0) {
        const uint8_t percent = batteryPercent > 100 ? 100 : batteryPercent;
        const uint16_t color = batteryRingColor(percent);
        constexpr int TOTAL_STEPS = 720;  // half-degree spacing keeps the arc solid
        const int steps = (static_cast<int>(percent) * TOTAL_STEPS + 50) / 100;
        const float radius = static_cast<float>(RING_R - 1);
        for (int i = 0; i <= steps; ++i) {
            const float angle =
                6.28318530718f * static_cast<float>(i) / static_cast<float>(TOTAL_STEPS);
            const int16_t x = static_cast<int16_t>(
                lroundf(CENTER_X + sinf(angle) * radius));
            const int16_t y = static_cast<int16_t>(
                lroundf(120.0f - cosf(angle) * radius));
            gfx->fillCircle(x, y, 1, color);
        }
        if (batteryCharging) drawChargeSparkles(percent, now);
    }
    drawBatteryBadge();
}

void drawThickLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                   int16_t radius, uint16_t color) {
    const int16_t dx = x1 - x0;
    const int16_t dy = y1 - y0;
    const int16_t steps = max(abs(dx), abs(dy));
    if (steps <= 0) {
        gfx->fillCircle(x0, y0, radius, color);
        return;
    }
    for (int16_t i = 0; i <= steps; ++i) {
        const int16_t x = static_cast<int16_t>(x0 + dx * i / steps);
        const int16_t y = static_cast<int16_t>(y0 + dy * i / steps);
        gfx->fillCircle(x, y, radius, color);
    }
}

// Small four-point twinkle used around the full-screen charging view.
void drawStar(int16_t cx, int16_t cy, int8_t arm, uint16_t color) {
    const int16_t span = static_cast<int16_t>(arm * 2 + 1);
    gfx->fillRect(cx - arm, cy, span, 1, color);
    gfx->fillRect(cx, cy - arm, 1, span, color);
    if (arm >= 2) {
        gfx->fillRect(cx - 1, cy - 1, 3, 3, color);
    }
}

// Full-screen charging view shown for 3 s when charging starts. It has no
// card or text: only a large battery icon whose fill level tracks the measured
// percentage and reads as flowing water (moving waves and rising bubbles)
// surrounded by twinkling stars. After the timeout the normal renderer paints
// the latest NAV / call / clock / status screen. If the battery divider is not
// wired, a half-filled water animation is shown so the visual can still be
// tested.
//
// The black background is cleared only on the first frame. Later frames erase
// and repaint just the star boxes and the battery interior so the screen never
// flashes black while animating.
void drawChargingScreen(uint32_t now, bool full) {
    constexpr int16_t BAT_X = 44;
    constexpr int16_t BAT_Y = 83;
    constexpr int16_t BAT_W = 134;
    constexpr int16_t BAT_H = 74;
    constexpr int16_t INNER_X = BAT_X + 3;
    constexpr int16_t INNER_Y = BAT_Y + 3;
    constexpr int16_t INNER_W = BAT_W - 6;
    constexpr int16_t INNER_H = BAT_H - 6;
    constexpr int16_t FILL_X = 50;
    constexpr int16_t FILL_Y = 89;
    constexpr int16_t FILL_MAX_W = 122;
    constexpr int16_t FILL_H = 62;

    if (full) gfx->fillScreen(COLOR_BG);

    // Twinkling stars placed around the outside of the battery. Each star's
    // small movement box is cleared before redrawing so old arms do not trail.
    static constexpr int16_t STAR_X[] = {
        120, 180, 217, 217, 180, 120, 60, 23, 23, 60};
    static constexpr int16_t STAR_Y[] = {
        18, 37, 88, 152, 203, 222, 203, 152, 88, 37};
    constexpr size_t STAR_COUNT = sizeof(STAR_X) / sizeof(STAR_X[0]);
    for (size_t i = 0; i < STAR_COUNT; ++i) {
        gfx->fillRect(STAR_X[i] - 6, STAR_Y[i] - 6, 13, 13, COLOR_BG);
        const float tw =
            0.5f + 0.5f * sinf(static_cast<float>(now) * 0.011f +
                               static_cast<float>(i) * 1.37f);
        if (tw < 0.28f) continue;
        const int8_t arm = tw > 0.78f ? 3 : (tw > 0.5f ? 2 : 1);
        const uint16_t color = tw > 0.68f ? COLOR_TEXT : COLOR_WAVE;
        const int16_t x = static_cast<int16_t>(
            STAR_X[i] + lroundf(sinf(static_cast<float>(now) * 0.0021f +
                                     static_cast<float>(i)) * 2.0f));
        const int16_t y = static_cast<int16_t>(
            STAR_Y[i] + lroundf(cosf(static_cast<float>(now) * 0.0018f +
                                     static_cast<float>(i) * 1.2f) * 2.0f));
        drawStar(x, y, arm, color);
    }

    // Clear only the battery interior; waves, bubbles and the bolt are redrawn
    // inside it. The border is redrawn afterwards to keep rounded corners crisp.
    gfx->fillRect(INNER_X, INNER_Y, INNER_W, INNER_H, COLOR_BG);

    uint8_t pct = 50;
    if (batteryValid) {
        pct = batteryPercent > 100 ? 100 : batteryPercent;
    }
    const int16_t fillW =
        static_cast<int16_t>((FILL_MAX_W * static_cast<unsigned>(pct) + 50) / 100);
    if (fillW > 0) {
        gfx->fillRect(FILL_X, FILL_Y, fillW, FILL_H, COLOR_CHARGE);

        // Three moving wave lines make the fill read as flowing water.
        for (int wave = 0; wave < 3; ++wave) {
            for (int16_t x = FILL_X; x < FILL_X + fillW; ++x) {
                const float phase =
                    static_cast<float>(x) * 0.11f -
                    static_cast<float>(now) * 0.0045f +
                    static_cast<float>(wave) * 2.1f;
                const int16_t y = static_cast<int16_t>(
                    FILL_Y + 10 + wave * 17 + lroundf(sinf(phase) * 3.0f));
                if (y > FILL_Y + 1 && y < FILL_Y + FILL_H - 2) {
                    gfx->fillRect(x, y, 1, 1, COLOR_WAVE);
                }
            }
        }

        // Bubbles rise through the filled part and sway gently.
        if (fillW > 14) {
            const int16_t span = static_cast<int16_t>(fillW - 12);
            for (int k = 0; k < 6; ++k) {
                const float rise = fmodf(
                    static_cast<float>(now) * 0.0011f *
                            (1.0f + 0.15f * static_cast<float>(k % 3)) +
                        static_cast<float>(k) * 0.173f,
                    1.0f);
                int16_t bx = static_cast<int16_t>(
                    FILL_X + 6 + ((k * 29 + 7) % span));
                bx = static_cast<int16_t>(
                    bx + lroundf(sinf(static_cast<float>(now) * 0.0025f +
                                      static_cast<float>(k) * 1.7f) * 3.0f));
                if (bx < FILL_X + 2) bx = FILL_X + 2;
                if (bx > FILL_X + fillW - 3) bx = FILL_X + fillW - 3;
                const int16_t by = static_cast<int16_t>(
                    FILL_Y + FILL_H - 4 -
                    lroundf(rise * static_cast<float>(FILL_H - 8)));
                if (k % 2 == 0) {
                    gfx->fillCircle(bx, by, 1,
                                    k % 3 == 0 ? COLOR_TEXT : COLOR_WAVE);
                } else {
                    gfx->fillRect(bx, by, 1, 1, COLOR_WAVE);
                }
            }
        }
    }

    // Battery border (3 px) and terminal nub.
    for (int i = 0; i < 3; ++i) {
        gfx->drawRoundRect(BAT_X + i, BAT_Y + i, BAT_W - 2 * i,
                           BAT_H - 2 * i, 12 - i, COLOR_CHARGE);
    }
    gfx->fillRoundRect(BAT_X + BAT_W - 1, BAT_Y + 22, 14, 30, 4, COLOR_CHARGE);

    // White lightning bolt with a thin black outline, centred in the battery.
    drawThickLine(122, 92, 102, 124, 3, COLOR_BG);
    drawThickLine(102, 124, 114, 124, 3, COLOR_BG);
    drawThickLine(114, 124, 101, 150, 3, COLOR_BG);
    drawThickLine(122, 92, 102, 124, 2, COLOR_TEXT);
    drawThickLine(102, 124, 114, 124, 2, COLOR_TEXT);
    drawThickLine(114, 124, 101, 150, 2, COLOR_TEXT);
}

// Always-on battery badge at the very top of the round panel. It stays clear
// of the ETA line (y=28) and sits inside the circle at the narrow top edge.
void drawBatteryBadge() {
    char buf[16];
    uint16_t color = COLOR_DIM;
    if (batteryValid) {
        snprintf(buf, sizeof(buf), "BAT %u%%",
                 static_cast<unsigned>(batteryPercent));
        color = batteryPercent <= 10 ? COLOR_BAD
              : batteryPercent <= 20 ? COLOR_WARN
                                     : COLOR_TEXT;
    } else {
        snprintf(buf, sizeof(buf), "BAT --%%");
    }
    drawCenteredText(buf, 6, 1, color);
}

// Seconds since local midnight, derived from the last phone sync. Uses a
// signed 64-bit accumulator so a negative UTC offset cannot underflow.
uint32_t localSecondOfDay(uint32_t now) {
    const int64_t elapsed =
        static_cast<int64_t>(now - clockSyncMs) / 1000;
    int64_t local = static_cast<int64_t>(clockEpochAtSync) + elapsed +
                    static_cast<int64_t>(clockTzOffsetMinutes) * 60;
    int64_t second = local % 86400;
    if (second < 0) second += 86400;
    return static_cast<uint32_t>(second);
}

void drawClockTime(uint32_t secondOfDay) {
    char buf[16];
    char meridiem[3] = "AM";
    if (!clockSynced) {
        snprintf(buf, sizeof(buf), "--:--:--");
    } else {
        const uint32_t h24 = secondOfDay / 3600;
        const uint32_t m = (secondOfDay / 60) % 60;
        const uint32_t s = secondOfDay % 60;
        uint32_t h12 = h24 % 12;
        if (h12 == 0) h12 = 12;
        meridiem[0] = h24 >= 12 ? 'P' : 'A';
        snprintf(buf, sizeof(buf), "%02u:%02u:%02u",
                 static_cast<unsigned>(h12), static_cast<unsigned>(m),
                 static_cast<unsigned>(s));
    }
    constexpr int16_t TIME_Y = 96;
    constexpr int16_t MER_Y = 136;
    constexpr uint8_t TIME_SIZE = 4;
    constexpr int16_t MER_SIZE = 2;
    constexpr int16_t MER_W = 6 * MER_SIZE;
    constexpr int16_t MER_H = 8 * MER_SIZE;
    constexpr int16_t TIME_CHAR_W = 6 * TIME_SIZE;
    constexpr int16_t TIME_CHAR_H = 8 * TIME_SIZE;
    const int16_t timeX = static_cast<int16_t>(
        (240 - static_cast<int16_t>(strlen(buf)) * TIME_CHAR_W) / 2);

    if (!clockTextValid) {
        // First paint of the clock screen: clear the whole fixed-width band.
        gfx->fillRect(20, 92, 200, 54, COLOR_BG);
        drawCenteredText(buf, TIME_Y, TIME_SIZE, COLOR_TEXT);
        if (clockSynced) drawCenteredText(meridiem, MER_Y, MER_SIZE, COLOR_DIM);
    } else {
        // Per-second update: repaint only the digits that changed. Clearing
        // the entire time band each second produced a visible blink (the band
        // went black before the text was redrawn).
        for (size_t i = 0; buf[i] != '\0'; ++i) {
            if (buf[i] == clockDrawnTime[i]) continue;
            const int16_t x = timeX + static_cast<int16_t>(i) * TIME_CHAR_W;
            gfx->fillRect(x, TIME_Y, TIME_CHAR_W, TIME_CHAR_H, COLOR_BG);
            gfx->setTextSize(TIME_SIZE);
            gfx->setTextColor(COLOR_TEXT, COLOR_BG);
            gfx->setCursor(x, TIME_Y);
            gfx->write(static_cast<uint8_t>(buf[i]));
        }
        if (clockSynced &&
            strncmp(meridiem, clockDrawnMeridiem, 2) != 0) {
            gfx->fillRect((240 - 2 * MER_W) / 2, MER_Y, 2 * MER_W, MER_H,
                          COLOR_BG);
            drawCenteredText(meridiem, MER_Y, MER_SIZE, COLOR_DIM);
        }
    }
    strncpy(clockDrawnTime, buf, sizeof(clockDrawnTime) - 1);
    clockDrawnTime[sizeof(clockDrawnTime) - 1] = '\0';
    memcpy(clockDrawnMeridiem, meridiem, sizeof(clockDrawnMeridiem));
    clockTextValid = true;
}

void drawClock(uint32_t secondOfDay, uint32_t now) {
    clockTextValid = false;
    gfx->fillScreen(COLOR_BG);
    drawRing(now);
    drawBatteryBadge();
    drawCenteredText("TIME", 62, 2, COLOR_DIM);
    drawClockTime(secondOfDay);
    // Leave clear breathing room below the AM/PM line so the hint does not
    // crowd it; still well inside the round bezel.
    drawCenteredText(clockSynced ? "DOUBLE PRESS: MAPS" : "NO TIME SYNC",
                     162, 1, COLOR_DIM);
}

void stroke(Pt a, Pt b, int16_t width, uint16_t color = COLOR_GLYPH) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float len = sqrtf(dx * dx + dy * dy);
    const int steps = len < 1.0f ? 1 : static_cast<int>(len);
    const int radius = static_cast<int>(lroundf(width * GLYPH_SCALE)) / 2;
    for (int i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        gfx->fillCircle(static_cast<int16_t>(lroundf(a.x + dx * t)),
                        static_cast<int16_t>(lroundf(a.y + dy * t)), radius, color);
    }
}

// Arrowhead whose tip points along `deg`, centred on `pos`.
void head(Pt pos, float deg, float halfWidth = 18.0f, float length = 24.0f,
          uint16_t color = COLOR_GLYPH) {
    const float w = halfWidth * GLYPH_SCALE;
    const float l = length * GLYPH_SCALE;
    const Pt tip = rotate({0, -l}, deg);
    const Pt baseL = rotate({-w, 0}, deg);
    const Pt baseR = rotate({w, 0}, deg);
    gfx->fillTriangle(static_cast<int16_t>(lroundf(pos.x + tip.x)),
                      static_cast<int16_t>(lroundf(pos.y + tip.y)),
                      static_cast<int16_t>(lroundf(pos.x + baseL.x)),
                      static_cast<int16_t>(lroundf(pos.y + baseL.y)),
                      static_cast<int16_t>(lroundf(pos.x + baseR.x)),
                      static_cast<int16_t>(lroundf(pos.y + baseR.y)), color);
}

// A plain arrow pointing along `deg` (0 = up, clockwise positive).
void arrow(float deg) {
    const float r = roundf(deg);
    stroke(atRot(0, 52, r), atRot(0, -24, r), 20);
    head(atRot(0, -24, r), r, 20, 34);
}

// Left/right turn as an L-shaped arrow: full-height shaft up, then the arm
// and head turn sideways near the top. Keeping the elbow high gives the turn
// icons the same visual height as the straight arrow after scaling.
void hook(bool left) {
    const float s = left ? -1.0f : 1.0f;
    constexpr float kElbowY = -20.0f;
    stroke(at({0, 54}), at({0, kElbowY}), 20);
    stroke(at({0, kElbowY}), at({s * 22, kElbowY}), 20);
    head(at({s * 24, kElbowY}), s * 90, 18, 26);
}

// A U-shaped arrow: up one side, over the top, down the other, with the
// arrowhead on the return arm. `bendRight` puts that arm on the right.
void uTurn(bool bendRight) {
    constexpr float kR = 18.0f;
    constexpr float kTop = -4.0f;
    const float s = bendRight ? -1.0f : 1.0f;  // side you come in on
    stroke(at({s * kR, 54}), at({s * kR, kTop}), 16);
    Pt prev = at({s * kR, kTop});
    for (int step = 1; step <= 16; ++step) {
        const float a = 3.14159265f * static_cast<float>(step) / 16.0f;
        const Pt p = at({s * kR * cosf(a), kTop - kR * sinf(a)});
        stroke(prev, p, 16);
        prev = p;
    }
    stroke(at({-s * kR, kTop}), at({-s * kR, 26}), 16);
    head(at({-s * kR, 26}), 180);
}

// Ring with an exit arrow at 12 o'clock; the exit number sits in the middle.
void roundabout(uint8_t maneuver) {
    constexpr float kR = 32.0f;
    constexpr int kSteps = 36;
    Pt prev = at({0, -kR});
    for (int i = 1; i <= kSteps; ++i) {
        const float a = 3.14159265f * 2.0f * static_cast<float>(i) / kSteps;
        const Pt p = at({kR * sinf(a), -kR * cosf(a)});
        stroke(prev, p, 9);
        prev = p;
    }
    head(at({0, -kR - 4}), 0);

    if (maneuver >= 0x09 && maneuver <= 0x0B) {
        char digit[2] = {static_cast<char>('1' + (maneuver - 0x09)), '\0'};
        gfx->setTextSize(3);
        gfx->setTextColor(COLOR_GLYPH, COLOR_BG);
        gfx->setCursor(CENTER_X - 9, CENTER_Y - 12);
        gfx->print(digit);
    }
}

void quadratic(Pt p0, Pt p1, Pt p2, int16_t width, int steps = 12) {
    Pt prev = p0;
    for (int i = 1; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float u = 1.0f - t;
        const Pt p = {u * u * p0.x + 2 * u * t * p1.x + t * t * p2.x,
                      u * u * p0.y + 2 * u * t * p1.y + t * t * p2.y};
        stroke(prev, p, width);
        prev = p;
    }
}

// Two lanes becoming one: the main arrow plus a branch joining from the right.
void merge() {
    arrow(0);
    quadratic(at({46, 54}), at({34, 4}), at({10, -8}), 12);
}

// Leave the main road: shaft up, then break away to the outside lane.
void exitRamp(bool left) {
    const float s = left ? -1.0f : 1.0f;
    stroke(at({-s * 6, 54}), at({-s * 6, 10}), 18);
    stroke(at({-s * 6, 10}), at({s * 30, -30}), 18);
    head(at({s * 36, -36}), s * 45);
}

// Keep left/right: straight on, with the other lane branching away.
void fork(bool left) {
    const float s = left ? -1.0f : 1.0f;
    arrow(0);
    quadratic(at({0, 26}), at({s * 12, -4}), at({s * 30, -26}), 12);
    head(at({s * 34, -30}), s * 20, 14, 20);
}

void offRoute() {
    stroke(at({-28, -28}), at({28, 28}), 20);
    stroke(at({28, -28}), at({-28, 28}), 20);
}

// Circular arrow: rerouting.
void reroute() {
    constexpr float kR = 32.0f;
    constexpr int kSteps = 30;
    Pt prev = at({kR, 0});
    for (int i = 1; i <= kSteps; ++i) {
        const float a = 1.6f * 3.14159265f * static_cast<float>(i) / kSteps;
        const Pt p = at({kR * cosf(a), kR * sinf(a)});
        stroke(prev, p, 12);
        prev = p;
    }
    head(prev, 1.6f * 180.0f / 3.14159265f + 90.0f, 16, 22);
}

void destination() {
    gfx->fillCircle(CENTER_X, CENTER_Y,
                    static_cast<int16_t>(lroundf(46 * GLYPH_SCALE)), COLOR_GLYPH);
    gfx->fillCircle(CENTER_X, CENTER_Y,
                    static_cast<int16_t>(lroundf(30 * GLYPH_SCALE)), COLOR_BG);
    gfx->fillCircle(CENTER_X, CENTER_Y,
                    static_cast<int16_t>(lroundf(12 * GLYPH_SCALE)), COLOR_GLYPH);
}

void drawGlyph(uint8_t maneuver) {
    switch (maneuver) {
        case 0x02: hook(true); break;    // left
        case 0x03: hook(false); break;   // right
        case 0x04: arrow(-30); break;    // slight left
        case 0x05: arrow(30); break;     // slight right
        case 0x06: arrow(-120); break;   // sharp left
        case 0x07: arrow(120); break;    // sharp right
        case 0x08: uTurn(LEFT_HAND_TRAFFIC); break;  // side unknown
        case 0x17: uTurn(false); break;  // U-turn left
        case 0x18: uTurn(true); break;   // U-turn right
        case 0x09:
        case 0x0A:
        case 0x0B:
        case 0x0C: roundabout(maneuver); break;
        case 0x0D: merge(); break;       // merge
        case 0x0E: fork(true); break;    // fork / keep left
        case 0x0F: fork(false); break;   // fork / keep right
        case 0x10: merge(); break;       // highway entrance
        case 0x11: exitRamp(LEFT_HAND_TRAFFIC); break;  // highway exit
        case 0x12:
        case 0x16: destination(); break; // arrive / destination
        case 0x13: reroute(); break;
        case 0x14: offRoute(); break;
        default: arrow(0); break;        // straight, start, none
    }
}

// ---------------------------------------------------------------------------
// Vector glyph descriptors for the icon morph animation. Every glyph is
// reduced to two 16-point polylines plus up to two arrowheads; morphing is a
// point/width/angle interpolation between the old and new descriptors.
constexpr uint8_t SHAPE_POINTS = 16;
constexpr uint8_t SHAPE_MAX_PATH = 24;

struct ShapeStroke {
    Pt p[SHAPE_POINTS];
    float width;
};

struct ShapeHead {
    Pt pos;
    float deg;
    float halfWidth;
    float length;
};

struct GlyphShape {
    ShapeStroke strokes[2];
    ShapeHead heads[2];
};

void resetShape(GlyphShape& s) {
    for (uint8_t k = 0; k < 2; ++k) {
        s.strokes[k].width = 0.0f;
        for (uint8_t i = 0; i < SHAPE_POINTS; ++i) {
            s.strokes[k].p[i] = {0.0f, 0.0f};
        }
        s.heads[k].pos = {0.0f, 0.0f};
        s.heads[k].deg = 0.0f;
        s.heads[k].halfWidth = 0.0f;
        s.heads[k].length = 0.0f;
    }
}

void setShapeLine(GlyphShape& s, uint8_t idx, Pt a, Pt b, float width) {
    ShapeStroke& st = s.strokes[idx];
    st.width = width;
    for (uint8_t i = 0; i < SHAPE_POINTS; ++i) {
        const float t = static_cast<float>(i) /
                        static_cast<float>(SHAPE_POINTS - 1);
        st.p[i] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
    }
}

void setShapePath(GlyphShape& s, uint8_t idx, const Pt* src, uint8_t count,
                  float width) {
    ShapeStroke& st = s.strokes[idx];
    st.width = width;
    if (count == 0) {
        for (uint8_t i = 0; i < SHAPE_POINTS; ++i) st.p[i] = {0.0f, 0.0f};
        return;
    }
    if (count == 1) {
        for (uint8_t i = 0; i < SHAPE_POINTS; ++i) st.p[i] = src[0];
        return;
    }
    float seg[SHAPE_MAX_PATH];
    float total = 0.0f;
    for (uint8_t i = 0; i < count - 1; ++i) {
        const float dx = src[i + 1].x - src[i].x;
        const float dy = src[i + 1].y - src[i].y;
        seg[i] = sqrtf(dx * dx + dy * dy);
        total += seg[i];
    }
    if (total <= 0.0001f) {
        for (uint8_t i = 0; i < SHAPE_POINTS; ++i) st.p[i] = src[0];
        return;
    }
    uint8_t segIdx = 0;
    float acc = 0.0f;
    for (uint8_t i = 0; i < SHAPE_POINTS; ++i) {
        const float target =
            total * static_cast<float>(i) / static_cast<float>(SHAPE_POINTS - 1);
        while (segIdx < count - 2 && acc + seg[segIdx] < target) {
            acc += seg[segIdx];
            ++segIdx;
        }
        float f = seg[segIdx] > 0.0001f ? (target - acc) / seg[segIdx] : 0.0f;
        if (f < 0.0f) f = 0.0f;
        if (f > 1.0f) f = 1.0f;
        st.p[i] = {
            src[segIdx].x + (src[segIdx + 1].x - src[segIdx].x) * f,
            src[segIdx].y + (src[segIdx + 1].y - src[segIdx].y) * f};
    }
}

void setShapeHead(GlyphShape& s, uint8_t idx, Pt pos, float deg,
                  float halfWidth, float length) {
    s.heads[idx] = {pos, deg, halfWidth, length};
}

void shapeArrow(GlyphShape& s, float deg) {
    const float r = roundf(deg);
    setShapeLine(s, 0, rotate({0, 52}, r), rotate({0, -24}, r), 20.0f);
    setShapeHead(s, 0, rotate({0, -24}, r), r, 20.0f, 34.0f);
}

void shapeHook(GlyphShape& s, bool left) {
    const float side = left ? -1.0f : 1.0f;
    constexpr float kElbowY = -20.0f;
    Pt path[3] = {{0.0f, 54.0f}, {0.0f, kElbowY}, {side * 22.0f, kElbowY}};
    setShapePath(s, 0, path, 3, 20.0f);
    setShapeHead(s, 0, {side * 24.0f, kElbowY}, side * 90.0f, 18.0f, 26.0f);
}

void shapeUTurn(GlyphShape& s, bool bendRight) {
    constexpr float kR = 18.0f;
    constexpr float kTop = -4.0f;
    const float side = bendRight ? -1.0f : 1.0f;
    Pt path[SHAPE_MAX_PATH];
    uint8_t n = 0;
    path[n++] = {side * kR, 54.0f};
    path[n++] = {side * kR, kTop};
    for (uint8_t step = 1; step <= 16; ++step) {
        const float a = 3.14159265f * static_cast<float>(step) / 16.0f;
        path[n++] = {side * kR * cosf(a), kTop - kR * sinf(a)};
    }
    path[n++] = {-side * kR, 26.0f};
    setShapePath(s, 0, path, n, 16.0f);
    setShapeHead(s, 0, {-side * kR, 26.0f}, 180.0f, 18.0f, 24.0f);
}

void shapeRoundabout(GlyphShape& s) {
    constexpr float kR = 32.0f;
    Pt path[SHAPE_POINTS];
    for (uint8_t i = 0; i < SHAPE_POINTS; ++i) {
        const float a = 3.14159265f * 2.0f * static_cast<float>(i) /
                        static_cast<float>(SHAPE_POINTS - 1);
        path[i] = {kR * sinf(a), -kR * cosf(a)};
    }
    setShapePath(s, 0, path, SHAPE_POINTS, 9.0f);
    setShapeHead(s, 0, {0.0f, -kR - 4.0f}, 0.0f, 18.0f, 24.0f);
}

void shapeQuadratic(Pt* dst, uint8_t& n, Pt p0, Pt p1, Pt p2) {
    constexpr uint8_t STEPS = 8;
    for (uint8_t i = 0; i <= STEPS; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(STEPS);
        const float u = 1.0f - t;
        dst[n++] = {u * u * p0.x + 2.0f * u * t * p1.x + t * t * p2.x,
                    u * u * p0.y + 2.0f * u * t * p1.y + t * t * p2.y};
    }
}

void shapeMerge(GlyphShape& s) {
    shapeArrow(s, 0.0f);
    Pt path[SHAPE_MAX_PATH];
    uint8_t n = 0;
    shapeQuadratic(path, n, {46.0f, 54.0f}, {34.0f, 4.0f}, {10.0f, -8.0f});
    setShapePath(s, 1, path, n, 12.0f);
}

void shapeFork(GlyphShape& s, bool left) {
    shapeArrow(s, 0.0f);
    const float side = left ? -1.0f : 1.0f;
    Pt path[SHAPE_MAX_PATH];
    uint8_t n = 0;
    shapeQuadratic(path, n, {0.0f, 26.0f}, {side * 12.0f, -4.0f},
                   {side * 30.0f, -26.0f});
    setShapePath(s, 1, path, n, 12.0f);
    setShapeHead(s, 1, {side * 34.0f, -30.0f}, side * 20.0f, 14.0f, 20.0f);
}

void shapeExitRamp(GlyphShape& s, bool left) {
    const float side = left ? -1.0f : 1.0f;
    Pt path[3] = {{-side * 6.0f, 54.0f},
                  {-side * 6.0f, 10.0f},
                  {side * 30.0f, -30.0f}};
    setShapePath(s, 0, path, 3, 18.0f);
    setShapeHead(s, 0, {side * 36.0f, -36.0f}, side * 45.0f, 18.0f, 24.0f);
}

void shapeOffRoute(GlyphShape& s) {
    setShapeLine(s, 0, {-28.0f, -28.0f}, {28.0f, 28.0f}, 20.0f);
    setShapeLine(s, 1, {28.0f, -28.0f}, {-28.0f, 28.0f}, 20.0f);
}

void shapeReroute(GlyphShape& s) {
    constexpr float kR = 32.0f;
    Pt path[17];
    uint8_t n = 0;
    for (uint8_t i = 0; i <= 16; ++i) {
        const float a = 1.6f * 3.14159265f * static_cast<float>(i) / 16.0f;
        path[n++] = {kR * cosf(a), kR * sinf(a)};
    }
    setShapePath(s, 0, path, n, 12.0f);
    setShapeHead(s, 0, path[n - 1], 1.6f * 180.0f / 3.14159265f + 90.0f,
                 16.0f, 22.0f);
}

void shapeDestination(GlyphShape& s) {
    Pt ring[SHAPE_POINTS];
    for (uint8_t i = 0; i < SHAPE_POINTS; ++i) {
        const float a = 3.14159265f * 2.0f * static_cast<float>(i) /
                        static_cast<float>(SHAPE_POINTS - 1);
        ring[i] = {38.0f * cosf(a), 38.0f * sinf(a)};
    }
    setShapePath(s, 0, ring, SHAPE_POINTS, 16.0f);
    Pt dot[1] = {{0.0f, 0.0f}};
    setShapePath(s, 1, dot, 1, 24.0f);
}

GlyphShape buildGlyphShape(uint8_t maneuver) {
    GlyphShape s;
    resetShape(s);
    switch (maneuver) {
        case 0x02: shapeHook(s, true); break;
        case 0x03: shapeHook(s, false); break;
        case 0x04: shapeArrow(s, -30.0f); break;
        case 0x05: shapeArrow(s, 30.0f); break;
        case 0x06: shapeArrow(s, -120.0f); break;
        case 0x07: shapeArrow(s, 120.0f); break;
        case 0x08: shapeUTurn(s, LEFT_HAND_TRAFFIC); break;
        case 0x17: shapeUTurn(s, false); break;
        case 0x18: shapeUTurn(s, true); break;
        case 0x09:
        case 0x0A:
        case 0x0B:
        case 0x0C: shapeRoundabout(s); break;
        case 0x0D: shapeMerge(s); break;
        case 0x0E: shapeFork(s, true); break;
        case 0x0F: shapeFork(s, false); break;
        case 0x10: shapeMerge(s); break;
        case 0x11: shapeExitRamp(s, LEFT_HAND_TRAFFIC); break;
        case 0x12:
        case 0x16: shapeDestination(s); break;
        case 0x13: shapeReroute(s); break;
        case 0x14: shapeOffRoute(s); break;
        default: shapeArrow(s, 0.0f); break;
    }
    return s;
}

float lerpAngle(float a, float b, float t) {
    float d = fmodf(b - a + 540.0f, 360.0f) - 180.0f;
    return a + d * t;
}

void lerpShape(const GlyphShape& a, const GlyphShape& b, float t,
               GlyphShape& out) {
    for (uint8_t k = 0; k < 2; ++k) {
        out.strokes[k].width =
            a.strokes[k].width + (b.strokes[k].width - a.strokes[k].width) * t;
        for (uint8_t i = 0; i < SHAPE_POINTS; ++i) {
            out.strokes[k].p[i] = {
                a.strokes[k].p[i].x +
                    (b.strokes[k].p[i].x - a.strokes[k].p[i].x) * t,
                a.strokes[k].p[i].y +
                    (b.strokes[k].p[i].y - a.strokes[k].p[i].y) * t};
        }
        out.heads[k].pos = {
            a.heads[k].pos.x + (b.heads[k].pos.x - a.heads[k].pos.x) * t,
            a.heads[k].pos.y + (b.heads[k].pos.y - a.heads[k].pos.y) * t};
        out.heads[k].deg = lerpAngle(a.heads[k].deg, b.heads[k].deg, t);
        out.heads[k].halfWidth =
            a.heads[k].halfWidth +
            (b.heads[k].halfWidth - a.heads[k].halfWidth) * t;
        out.heads[k].length =
            a.heads[k].length + (b.heads[k].length - a.heads[k].length) * t;
    }
}

void drawGlyphShape(const GlyphShape& s) {
    for (uint8_t k = 0; k < 2; ++k) {
        if (s.strokes[k].width < 0.5f) continue;
        const int16_t width =
            static_cast<int16_t>(lroundf(s.strokes[k].width));
        for (uint8_t i = 0; i < SHAPE_POINTS - 1; ++i) {
            stroke(at(s.strokes[k].p[i]), at(s.strokes[k].p[i + 1]), width);
        }
    }
    for (uint8_t k = 0; k < 2; ++k) {
        if (s.heads[k].length < 0.5f || s.heads[k].halfWidth < 0.5f) continue;
        head(at(s.heads[k].pos), s.heads[k].deg, s.heads[k].halfWidth,
             s.heads[k].length);
    }
}

struct NavInstruction {
    const char* action;
    // Preposition shown beside the distance: "IN" for turns and arrivals,
    // "FOR" for straight-ahead stretches, nullptr for status-only screens.
    const char* preposition;
};

NavInstruction instructionFor(uint8_t maneuver) {
    switch (maneuver) {
        case 0x00: return {"NO ROUTE", nullptr};
        case 0x01: return {"GO STRAIGHT", "FOR"};
        case 0x02: return {"TURN LEFT", "IN"};
        case 0x03: return {"TURN RIGHT", "IN"};
        case 0x04: return {"BEAR LEFT", "IN"};
        case 0x05: return {"BEAR RIGHT", "IN"};
        case 0x06: return {"SHARP LEFT", "IN"};
        case 0x07: return {"SHARP RIGHT", "IN"};
        case 0x08: return {"MAKE A U-TURN", "IN"};
        case 0x09: return {"TAKE 1ST EXIT", "IN"};
        case 0x0A: return {"TAKE 2ND EXIT", "IN"};
        case 0x0B: return {"TAKE 3RD EXIT", "IN"};
        case 0x0C: return {"TAKE ROUNDABOUT", "IN"};
        case 0x0D: return {"MERGE", "IN"};
        case 0x0E: return {"KEEP LEFT", "IN"};
        case 0x0F: return {"KEEP RIGHT", "IN"};
        case 0x10: return {"TAKE RAMP", "IN"};
        case 0x11: return {"TAKE EXIT", "IN"};
        case 0x12: return {"ARRIVED", nullptr};
        case 0x13: return {"REROUTING", nullptr};
        case 0x14: return {"OFF ROUTE", nullptr};
        case 0x15: return {"STARTING NAV", nullptr};
        case 0x16: return {"DESTINATION", "IN"};
        case 0x17: return {"U-TURN LEFT", "IN"};
        case 0x18: return {"U-TURN RIGHT", "IN"};
        default: return {"UNKNOWN", nullptr};
    }
}

// Turn label row: the action only ("TURN LEFT", "KEEP RIGHT"). The distance
// row below joins it as one sentence ("IN 300M").
void drawInstructionLabel(uint8_t maneuver) {
    drawCenteredText(instructionFor(maneuver).action, TURN_LABEL_Y, 2,
                     COLOR_INK);
}

// Arrival estimate, kept on its own line so it never mixes with the distance
// to the next turn. The frame carries minutes remaining, not a clock time.
void drawEta(uint16_t etaMin) {
    if (etaMin == orbit::UNKNOWN) return;
    char buf[24];
    if (etaMin < 60) {
        snprintf(buf, sizeof(buf), "ETA %u MIN", static_cast<unsigned>(etaMin));
    } else {
        // Compact combined hours + minutes; the longer "1 HR 40 MIN" form
        // clips against the round bezel, so keep it 11 chars max.
        snprintf(buf, sizeof(buf), "ETA %uHR %02uM",
                 static_cast<unsigned>(etaMin / 60),
                 static_cast<unsigned>(etaMin % 60));
    }
    drawCenteredText(buf, 28, 2, COLOR_DIM);
}

void formatDistance(uint16_t distanceM, char* buf, size_t bufSize) {
    if (distanceM == orbit::UNKNOWN) {
        snprintf(buf, bufSize, "--");
    } else if (distanceM >= 1000) {
        snprintf(buf, bufSize, "%u.%uKM",
                 static_cast<unsigned>(distanceM / 1000),
                 static_cast<unsigned>((distanceM % 1000) / 100));
    } else {
        snprintf(buf, bufSize, "%uM", static_cast<unsigned>(distanceM));
    }
}

// Distance row. Known distances get a smaller preposition ("IN" or "FOR")
// on the same baseline as the large 3x distance, so the screen reads
// "TURN LEFT" / "IN 300M" or "GO STRAIGHT" / "FOR 2.8KM". Longer values
// fall back to 2x for the whole line so they never clip against the round
// bezel. Unknown distance keeps "--" with no preposition.
void drawDistance(uint16_t distanceM, const char* preposition, int16_t y) {
    char buf[24];
    formatDistance(distanceM, buf, sizeof(buf));
    if (distanceM == orbit::UNKNOWN || preposition == nullptr) {
        if (distanceM == orbit::UNKNOWN) {
            drawCenteredText(buf, y, 3, COLOR_TEXT);
        }
        return;
    }

    constexpr uint8_t PREFIX_SIZE = 2;
    constexpr uint8_t DIST_SIZE = 3;
    constexpr int16_t GAP = 8;
    const int16_t prefixW =
        static_cast<int16_t>(strlen(preposition)) * 6 * PREFIX_SIZE;
    const int16_t distW =
        static_cast<int16_t>(strlen(buf)) * 6 * DIST_SIZE;
    if (prefixW + GAP + distW <= DISTANCE_MAX_W) {
        const int16_t totalW = prefixW + GAP + distW;
        const int16_t x = (240 - totalW) / 2;
        gfx->setTextSize(PREFIX_SIZE);
        gfx->setTextColor(COLOR_TEXT, COLOR_BG);
        gfx->setCursor(x, y + (DIST_SIZE - PREFIX_SIZE) * 8);
        gfx->print(preposition);
        gfx->setTextSize(DIST_SIZE);
        gfx->setTextColor(COLOR_TEXT, COLOR_BG);
        gfx->setCursor(x + prefixW + GAP, y);
        gfx->print(buf);
        return;
    }

    char line[32];
    snprintf(line, sizeof(line), "%s %s", preposition, buf);
    drawCenteredText(line, y + (DIST_SIZE - PREFIX_SIZE) * 4, PREFIX_SIZE,
                     COLOR_TEXT);
}

void sanitizeText(const char* src, char* out, size_t outSize) {
    if (outSize == 0) return;
    size_t j = 0;
    bool lastQuestion = false;
    for (size_t i = 0; src != nullptr && src[i] != '\0' && j + 1 < outSize;) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        if (c < 0x80) {
            if (c >= 0x20 && c < 0x7F) {
                out[j++] = static_cast<char>(c);
                lastQuestion = false;
            }
            ++i;
        } else {
            if (!lastQuestion) {
                out[j++] = '?';
                lastQuestion = true;
            }
            ++i;
            while (src[i] != '\0' &&
                   (static_cast<unsigned char>(src[i]) & 0xC0) == 0x80) {
                ++i;
            }
        }
    }
    out[j] = '\0';
    while (j > 0 && out[j - 1] == ' ') out[--j] = '\0';
    size_t start = 0;
    while (out[start] == ' ') ++start;
    if (start > 0 && start <= j) memmove(out, out + start, j - start + 1);
}

// Full-screen call overlay. The display has no graphics for a phone handset,
// so the caller label and the one button action are the whole screen.
void drawCall(uint8_t state, const char* label, uint32_t now) {
    gfx->fillScreen(COLOR_BG);
    const bool ringing = state == orbit::CALL_RINGING;
    drawCenteredText(ringing ? "INCOMING CALL" : "IN CALL", 62, 2,
                     ringing ? COLOR_LINK : COLOR_WARN);

    char clean[orbit::CALL_LABEL_MAX + 2];
    sanitizeText(label, clean, sizeof(clean));
    if (clean[0] == '\0') {
        snprintf(clean, sizeof(clean), "%s",
                 ringing ? "UNKNOWN CALLER" : "CONNECTED");
    }
    if (strlen(clean) <= 10) {
        drawCenteredText(clean, 106, 3, COLOR_TEXT);
    } else {
        drawCenteredText(clean, 112, 2, COLOR_TEXT);
    }
    drawCenteredText("SHORT PRESS: DECLINE", 186, 1, COLOR_DIM);
    drawRing(now);
    drawBatteryBadge();
}

// Road name line is only shown where it helps the rider choose the right
// turn/exit. Straight stretches and status screens stay uncluttered.
bool showsRoadName(uint8_t maneuver) {
    switch (maneuver) {
        case 0x02:
        case 0x03:
        case 0x04:
        case 0x05:
        case 0x06:
        case 0x07:
        case 0x08:
        case 0x09:
        case 0x0A:
        case 0x0B:
        case 0x0C:
        case 0x0D:
        case 0x0E:
        case 0x0F:
        case 0x10:
        case 0x11:
        case 0x17:
        case 0x18:
            return true;
        default:
            return false;
    }
}

void drawRoadName(uint8_t maneuver, const char* road) {
    if (!showsRoadName(maneuver) || road == nullptr || road[0] == '\0') return;
    constexpr char PREFIX[] = "ONTO ";
    constexpr size_t PREFIX_LEN = sizeof(PREFIX) - 1;
    constexpr size_t NAME_CHARS = ROAD_MAX_CHARS - PREFIX_LEN;  // 13
    const size_t roadLen = strlen(road);
    const size_t take = roadLen <= NAME_CHARS ? roadLen : NAME_CHARS - 2;
    char line[ROAD_MAX_CHARS + 1];
    memcpy(line, PREFIX, PREFIX_LEN);
    for (size_t i = 0; i < take; ++i) {
        char c = road[i];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        line[PREFIX_LEN + i] = c;
    }
    size_t len = PREFIX_LEN + take;
    if (roadLen > NAME_CHARS) {
        line[len++] = '.';
        line[len++] = '.';
    }
    line[len] = '\0';
    drawCenteredText(line, ROAD_Y, 1, COLOR_DIM);
}

void drawNav(uint8_t maneuver, uint16_t distanceM, uint16_t etaMin,
             const char* road, uint32_t now) {
    gfx->fillScreen(COLOR_BG);
    drawEta(etaMin);
    drawGlyph(maneuver);
    drawInstructionLabel(maneuver);
    const NavInstruction inst = instructionFor(maneuver);
    if (inst.preposition != nullptr) {
        drawDistance(distanceM, inst.preposition, DISTANCE_Y);
    }
    drawRoadName(maneuver, road);
    drawRing(now);
    drawBatteryBadge();
}

// Partial update regions stay strictly inside the link ring. Clearing only the
// element that changed avoids the full-black flash from fillScreen().
void clearGlyphArea() { gfx->fillRect(60, 48, 120, 102, COLOR_BG); }
void clearEtaArea() { gfx->fillRect(49, 27, 142, 17, COLOR_BG); }
void clearTurnLabelArea() { gfx->fillRect(30, 150, 180, 18, COLOR_BG); }
void clearDistanceArea() { gfx->fillRect(43, 178, 154, 27, COLOR_BG); }
void clearRoadArea() { gfx->fillRect(65, 210, 110, 12, COLOR_BG); }
void clearBatteryBadgeArea() { gfx->fillRect(94, 5, 52, 10, COLOR_BG); }

constexpr uint32_t MORPH_MS = 280;
constexpr uint32_t MORPH_FRAME_MS = 35;

bool navMorphActive = false;
uint32_t navMorphStartMs = 0;
uint32_t navMorphNextMs = 0;
uint8_t navMorphTarget = 0;
GlyphShape navMorphFrom;
GlyphShape navMorphTo;

float morphProgress(uint32_t now) {
    if (!navMorphActive) return 1.0f;
    const uint32_t elapsed = now - navMorphStartMs;
    if (elapsed >= MORPH_MS) return 1.0f;
    const float t = static_cast<float>(elapsed) / static_cast<float>(MORPH_MS);
    return t * t * (3.0f - 2.0f * t);
}

void startGlyphMorph(uint8_t fromManeuver, uint8_t toManeuver, uint32_t now) {
    if (navMorphActive) {
        const float t = morphProgress(now);
        GlyphShape current;
        lerpShape(navMorphFrom, navMorphTo, t, current);
        navMorphFrom = current;
    } else {
        navMorphFrom = buildGlyphShape(fromManeuver);
    }
    navMorphTo = buildGlyphShape(toManeuver);
    navMorphTarget = toManeuver;
    navMorphStartMs = now;
    navMorphNextMs = now + MORPH_FRAME_MS;
    navMorphActive = true;
}

void drawMorphFrame(uint32_t now) {
    if (!navMorphActive) return;
    const float t = morphProgress(now);
    clearGlyphArea();
    if (t >= 1.0f) {
        navMorphActive = false;
        drawGlyph(navMorphTarget);
        return;
    }
    GlyphShape current;
    lerpShape(navMorphFrom, navMorphTo, t, current);
    drawGlyphShape(current);
    navMorphNextMs = now + MORPH_FRAME_MS;
}

void updateNav(uint8_t maneuver, uint16_t distanceM, uint16_t etaMin,
               uint8_t oldManeuver, uint16_t oldDistance, uint16_t oldEta,
               const char* road, bool roadChanged, bool batteryChanged,
               uint32_t now) {
    const bool maneuverChanged = maneuver != oldManeuver;
    if (maneuverChanged) {
        startGlyphMorph(oldManeuver, maneuver, now);
        clearTurnLabelArea();
        drawInstructionLabel(maneuver);
    }
    if (etaMin != oldEta) {
        clearEtaArea();
        drawEta(etaMin);
    }
    if (maneuverChanged || distanceM != oldDistance) {
        clearDistanceArea();
        const NavInstruction inst = instructionFor(maneuver);
        if (inst.preposition != nullptr) {
            drawDistance(distanceM, inst.preposition, DISTANCE_Y);
        }
    }
    if (maneuverChanged || roadChanged) {
        clearRoadArea();
        drawRoadName(maneuver, road);
    }
    if (batteryChanged) {
        clearBatteryBadgeArea();
        drawBatteryBadge();
        drawRing(now);
    }
}

struct StatusLine {
    const char* text;
    int16_t y;
    uint8_t size;
    uint16_t color;
};

constexpr uint8_t STATUS_MAX_LINES = 3;
constexpr uint32_t STATUS_CHAR_MS = 18;
constexpr uint32_t STATUS_LINE_DELAY_MS = 90;
constexpr uint32_t STATUS_FRAME_MS = 30;

StatusLine statusLines[STATUS_MAX_LINES];
uint8_t statusLineCount = 0;
uint8_t statusDrawnChars[STATUS_MAX_LINES] = {0};
uint32_t statusAnimStartMs = 0;
uint32_t statusAnimNextMs = 0;
bool statusAnimActive = false;

bool isStatusScreen(Screen screen) {
    return screen == Screen::WAITING ||
           screen == Screen::START_RECORDING ||
           screen == Screen::START_JOURNEY ||
           screen == Screen::JOURNEY_WAITING;
}

uint8_t statusLinesFor(Screen screen, StatusLine out[STATUS_MAX_LINES]) {
    switch (screen) {
        case Screen::WAITING:
            out[0] = {"WAITING", 96, 3, COLOR_DIM};
            out[1] = {"FOR PHONE", 134, 2, COLOR_DIM};
            return 2;
        case Screen::START_RECORDING:
            out[0] = {"START", 62, 4, COLOR_INK};
            out[1] = {"RECORDING", 108, 3, COLOR_TEXT};
            out[2] = {"IN ORBIT APP", 166, 2, COLOR_DIM};
            return 3;
        case Screen::START_JOURNEY:
            out[0] = {"START", 62, 4, COLOR_INK};
            out[1] = {"JOURNEY", 108, 3, COLOR_TEXT};
            out[2] = {"IN GOOGLE MAPS", 166, 2, COLOR_DIM};
            return 3;
        case Screen::JOURNEY_WAITING:
            out[0] = {"JOURNEY", 78, 3, COLOR_TEXT};
            out[1] = {"ACTIVE", 114, 3, COLOR_INK};
            out[2] = {"WAITING FOR MAPS", 166, 2, COLOR_DIM};
            return 3;
        default:
            return 0;
    }
}

void startStatusScreen(Screen screen, uint32_t now) {
    gfx->fillScreen(COLOR_BG);
    drawRing(now);
    drawBatteryBadge();
    statusLineCount = statusLinesFor(screen, statusLines);
    for (uint8_t i = 0; i < STATUS_MAX_LINES; ++i) statusDrawnChars[i] = 0;
    statusAnimStartMs = now;
    statusAnimNextMs = now + STATUS_FRAME_MS;
    statusAnimActive = statusLineCount > 0;
}

void stepStatusScreen(uint32_t now) {
    if (!statusAnimActive) return;
    const uint32_t elapsed = now - statusAnimStartMs;
    bool remaining = false;
    for (uint8_t i = 0; i < statusLineCount; ++i) {
        const StatusLine& line = statusLines[i];
        const uint32_t len = static_cast<uint32_t>(strlen(line.text));
        uint32_t target = 0;
        const uint32_t lineStart =
            static_cast<uint32_t>(i) * STATUS_LINE_DELAY_MS;
        if (elapsed >= lineStart) {
            target = (elapsed - lineStart) / STATUS_CHAR_MS;
            if (target > len) target = len;
        }
        while (statusDrawnChars[i] < target) {
            const uint8_t idx = statusDrawnChars[i]++;
            const int16_t startX =
                static_cast<int16_t>((240 - static_cast<int32_t>(len) * 6 *
                                                line.size) / 2);
            gfx->setTextSize(line.size);
            gfx->setTextColor(line.color, COLOR_BG);
            gfx->setCursor(startX + static_cast<int16_t>(idx) * 6 * line.size,
                           line.y);
            gfx->write(static_cast<uint8_t>(line.text[idx]));
        }
        if (statusDrawnChars[i] < len) remaining = true;
    }
    if (remaining) {
        statusAnimNextMs = now + STATUS_FRAME_MS;
    } else {
        statusAnimActive = false;
    }
}

void drawSplash(uint32_t elapsed, bool full, uint32_t now) {
    constexpr char LOGO[] = "ORBIT";
    constexpr int16_t LOGO_SIZE = 5;
    constexpr int16_t LOGO_Y = 84;
    constexpr int16_t CHAR_W = 6 * LOGO_SIZE;
    constexpr int16_t CHAR_H = 7 * LOGO_SIZE;
    constexpr int16_t START_X = (240 - SPLASH_LOGO_LEN * CHAR_W) / 2;

    if (full) {
        gfx->fillScreen(COLOR_BG);
        memset(splashLetterState, 0, sizeof(splashLetterState));
        splashSweepWidth = 0;
        splashVersionDrawn = false;
        drawRing(now);
        drawBatteryBadge();
    }

    uint8_t revealed = static_cast<uint8_t>(elapsed / SPLASH_LETTER_MS) + 1;
    if (revealed > SPLASH_LOGO_LEN) revealed = SPLASH_LOGO_LEN;
    for (uint8_t i = 0; i < revealed; ++i) {
        // Newest letter flashes white for one letter interval, then settles
        // into the Orbit amber. Only the changed letter cell is repainted.
        const bool fresh = elapsed - i * SPLASH_LETTER_MS < SPLASH_LETTER_MS;
        const uint8_t want = fresh ? 1 : 2;
        if (splashLetterState[i] == want) continue;
        gfx->fillRect(START_X + i * CHAR_W, LOGO_Y, CHAR_W, CHAR_H, COLOR_BG);
        gfx->setTextSize(LOGO_SIZE);
        gfx->setTextColor(fresh ? COLOR_TEXT : COLOR_INK, COLOR_BG);
        gfx->setCursor(START_X + i * CHAR_W, LOGO_Y);
        gfx->write(static_cast<uint8_t>(LOGO[i]));
        splashLetterState[i] = want;
    }

    const uint32_t sweepStart = SPLASH_LETTER_MS * (SPLASH_LOGO_LEN - 1);
    if (elapsed >= sweepStart) {
        const uint32_t sweepW = (elapsed - sweepStart) * 150 / 260;
        const uint16_t w = static_cast<uint16_t>(sweepW > 150 ? 150 : sweepW);
        if (w > splashSweepWidth) {
            // Width only grows and stays centred over the old line, so overdraw
            // is enough; no full clear is needed.
            gfx->fillRect((240 - static_cast<int16_t>(w)) / 2, 134,
                          static_cast<int16_t>(w), 2, COLOR_INK);
            splashSweepWidth = static_cast<uint8_t>(w);
        }
    }

    if (!splashVersionDrawn && splashVersion != nullptr &&
        elapsed >= SPLASH_VERSION_MS) {
        drawCenteredText(splashVersion, 150, 2, COLOR_DIM);
        splashVersionDrawn = true;
    }
}

const char* screenName(Screen screen) {
    switch (screen) {
        case Screen::SPLASH: return "SPLASH";
        case Screen::WAITING: return "WAITING";
        case Screen::START_RECORDING: return "START_RECORDING";
        case Screen::START_JOURNEY: return "START_JOURNEY";
        case Screen::JOURNEY_WAITING: return "JOURNEY_WAITING";
        case Screen::NAV: return "NAV";
        case Screen::CALL: return "CALL";
        case Screen::CLOCK: return "CLOCK";
        case Screen::CHARGING: return "CHARGING";
        case Screen::NONE:
        default: return "NONE";
    }
}

}  // namespace

bool begin(const char* version, bool showSplash) {
    bus = new Arduino_ESP32SPI(PIN_DC, PIN_CS, PIN_SCLK, PIN_MOSI, GFX_NOT_DEFINED);
    if (bus == nullptr) return false;
    gfx = new Arduino_GC9A01(bus, PIN_RST, 0 /*rotation*/, true /*IPS*/);
    if (gfx == nullptr) return false;

    if (!gfx->begin(ORBIT_DISPLAY_SPI_HZ)) {
        ready = false;
        return false;
    }
    ready = true;

    batteryValid = orbit::battery::valid();
    batteryPercent = orbit::battery::percent();
    batteryCharging = orbit::battery::charging();
    drawnBatteryValid = batteryValid;
    drawnBatteryPercent = batteryPercent;

    splashVersion = version;
    splashStartMs = millis();
    splashNextMs = splashStartMs + SPLASH_FRAME_MS;
    drawnLink = false;
    drawnScreen = showSplash ? Screen::SPLASH : Screen::NONE;
    // Skipping the splash lets setup() go straight to the low-battery screen
    // and sleep without first painting an "O" that a brownout would freeze.
    if (showSplash) {
        drawSplash(0, true, splashStartMs);
    }
    return true;
}

void requestNav(uint8_t maneuver, uint16_t distanceM, uint16_t etaMin, uint8_t flags) {
    (void)flags;
    reqManeuver = maneuver;
    reqDistance = distanceM;
    reqEta = etaMin;
    idlePending = false;
    navPending = true;
}

void requestIdle() {
    navPending = false;
    idlePending = true;
}

void requestRoad(const char* label) {
    portENTER_CRITICAL(&roadMux);
    size_t n = 0;
    if (label != nullptr) {
        while (label[n] != '\0' && n < orbit::ROAD_LABEL_MAX) {
            reqRoadLabel[n] = label[n];
            ++n;
        }
    }
    reqRoadLabel[n] = '\0';
    roadPending = true;
    portEXIT_CRITICAL(&roadMux);
}

void requestApp(bool isRecording, bool mapsJourneyActive) {
    portENTER_CRITICAL(&appMux);
    reqRecording = isRecording;
    reqJourneyActive = mapsJourneyActive;
    appPending = true;
    portEXIT_CRITICAL(&appMux);
}

void requestTime(uint32_t epochSeconds, int16_t tzOffsetMinutes) {
    portENTER_CRITICAL(&timeMux);
    reqEpochSeconds = epochSeconds;
    reqTzOffsetMinutes = tzOffsetMinutes;
    timePending = true;
    portEXIT_CRITICAL(&timeMux);
}

void toggleClock() { clockMode = !clockMode; }

void setPreview(bool enabled) { previewOverride = enabled; }

void requestCall(uint8_t type, const char* label) {
    portENTER_CRITICAL(&callMux);
    reqCallType = type;
    size_t n = 0;
    if (label != nullptr) {
        while (label[n] != '\0' && n < orbit::CALL_LABEL_MAX) {
            reqCallLabel[n] = label[n];
            ++n;
        }
    }
    reqCallLabel[n] = '\0';
    callPending = true;
    portEXIT_CRITICAL(&callMux);
}

void setLink(bool up) { linkUp = up; }

void showLowBattery() {
    if (!ready || gfx == nullptr) return;
    gfx->fillScreen(COLOR_BG);
    batteryValid = orbit::battery::valid();
    batteryPercent = orbit::battery::percent();
    batteryCharging = false;
    drawBatteryBadge();
    drawCenteredText("LOW BATTERY", 96, 3, COLOR_BAD);
    drawCenteredText("CHARGE ME", 132, 2, COLOR_DIM);
}

void powerOff() {
    if (ready && gfx != nullptr) {
        // Clear the retained GRAM first. The panel can briefly output its old
        // frame when it wakes during boot; a black frame avoids flashing the
        // previous navigation screen before the splash animation starts.
        gfx->fillScreen(COLOR_BG);
        gfx->displayOff();
    }
}

void render(uint32_t now) {
    if (!ready) return;

    // Consume the APP state update, if any.
    bool hasAppUpdate = false;
    bool newRecording = false;
    bool newJourney = false;
    portENTER_CRITICAL(&appMux);
    if (appPending) {
        appPending = false;
        hasAppUpdate = true;
        newRecording = reqRecording;
        newJourney = reqJourneyActive;
    }
    portEXIT_CRITICAL(&appMux);

    if (hasAppUpdate) {
        appKnown = true;
        recording = newRecording;
        journeyActive = newJourney;
    }

    // Clear old navigation as soon as recording stops or Maps has no ongoing
    // journey. A later APP=true + fresh NAV restarts from clean state.
    if (appKnown && (!recording || !journeyActive) && !previewOverride) {
        haveNav = false;
        navPending = false;
    }

    // Consume the call overlay update, if any.
    bool hasPendingCall = false;
    uint8_t newCallType = 0;
    char newCallLabel[sizeof(callLabel)] = {0};
    portENTER_CRITICAL(&callMux);
    if (callPending) {
        callPending = false;
        hasPendingCall = true;
        newCallType = reqCallType;
        memcpy(newCallLabel, reqCallLabel, sizeof(newCallLabel));
    }
    portEXIT_CRITICAL(&callMux);

    if (hasPendingCall) {
        const uint8_t next =
            (newCallType == orbit::CALL_RINGING || newCallType == orbit::CALL_ACTIVE)
                ? newCallType
                : 0;
        callState = next;
        if (next != 0) {
            memcpy(callLabel, newCallLabel, sizeof(callLabel));
            callLabel[sizeof(callLabel) - 1] = '\0';
        } else {
            callLabel[0] = '\0';
        }
    }

    // Consume the road-name update, if any.
    bool hasPendingRoad = false;
    char newRoad[sizeof(navRoad)] = {0};
    portENTER_CRITICAL(&roadMux);
    if (roadPending) {
        roadPending = false;
        hasPendingRoad = true;
        memcpy(newRoad, reqRoadLabel, sizeof(newRoad));
    }
    portEXIT_CRITICAL(&roadMux);
    bool roadChanged = false;
    if (hasPendingRoad) {
        char clean[sizeof(navRoad)] = {0};
        sanitizeText(newRoad, clean, sizeof(clean));
        if (strncmp(clean, navRoad, sizeof(navRoad)) != 0) {
            memcpy(navRoad, clean, sizeof(navRoad));
            navRoad[sizeof(navRoad) - 1] = '\0';
            roadChanged = true;
        }
    }

    batteryValid = orbit::battery::valid();
    batteryPercent = orbit::battery::percent();
    batteryCharging = orbit::battery::charging();

    const bool chargeStarted = batteryCharging && !chargePrevious;
    chargePrevious = batteryCharging;
    if (chargeStarted) {
        chargeScreenUntilMs = now + CHARGE_SCREEN_MS;
        chargeAnimNextMs = now;
    }
    const bool chargeAnimDue =
        batteryCharging && static_cast<int32_t>(now - chargeAnimNextMs) >= 0;
    if (chargeAnimDue) chargeAnimNextMs = now + CHARGE_ANIM_MS;

    // Consume a phone wall-clock sync, if any.
    bool hasTimeUpdate = false;
    uint32_t newEpoch = 0;
    int16_t newTz = 0;
    portENTER_CRITICAL(&timeMux);
    if (timePending) {
        timePending = false;
        hasTimeUpdate = true;
        newEpoch = reqEpochSeconds;
        newTz = reqTzOffsetMinutes;
    }
    portEXIT_CRITICAL(&timeMux);
    if (hasTimeUpdate) {
        clockSynced = true;
        clockEpochAtSync = newEpoch;
        clockTzOffsetMinutes = newTz;
        clockSyncMs = now;
    }

    // Consume navigation state changes.
    if (idlePending) {
        idlePending = false;
        navPending = false;
        haveNav = false;
        navRoad[0] = '\0';
        idleSeen = true;
    }
    if (navPending) {
        navPending = false;
        navManeuver = reqManeuver;
        navDistance = reqDistance;
        navEta = reqEta;
        haveNav = true;
        idleSeen = false;
    }

    // If an APP=false state arrived after a late NAV write, drop that stale NAV.
    if (appKnown && (!recording || !journeyActive) && !previewOverride) {
        haveNav = false;
        navRoad[0] = '\0';
    }

    Screen base;
    if (previewOverride) {
        base = haveNav ? Screen::NAV : Screen::WAITING;
    } else if (clockMode) {
        base = Screen::CLOCK;
    } else if (!appKnown) {
        if (haveNav) {
            base = Screen::NAV;
        } else if (idleSeen ||
                   static_cast<uint32_t>(now - splashStartMs) >= SPLASH_MS) {
            base = Screen::WAITING;
        } else {
            base = Screen::SPLASH;
        }
    } else if (!recording) {
        base = Screen::START_RECORDING;
    } else if (!journeyActive) {
        base = Screen::START_JOURNEY;
    } else if (haveNav) {
        base = Screen::NAV;
    } else {
        base = Screen::JOURNEY_WAITING;
    }

    const Screen baseScreen = callState != 0 ? Screen::CALL : base;
    const bool chargeScreenActive =
        batteryCharging && static_cast<int32_t>(chargeScreenUntilMs - now) >= 0;
    const Screen screen =
        chargeScreenActive ? Screen::CHARGING : baseScreen;
    if (baseScreen != Screen::NAV && navMorphActive) navMorphActive = false;
    if (!isStatusScreen(baseScreen) && statusAnimActive) statusAnimActive = false;
    const bool batteryChanged =
        batteryValid != drawnBatteryValid ||
        (batteryValid && batteryPercent != drawnBatteryPercent);
    const bool chargingChanged = batteryCharging != drawnBatteryCharging;
    const uint32_t clockSecond = clockSynced ? localSecondOfDay(now) : 0;

    bool redraw = screen != drawnScreen;
    if (!redraw) {
        if (screen == Screen::NAV) {
            redraw = navManeuver != drawnManeuver ||
                     navDistance != drawnDistance ||
                     navEta != drawnEta ||
                     roadChanged;
        } else if (screen == Screen::CALL) {
            redraw = callState != drawnCallState ||
                     strncmp(callLabel, drawnCallLabel, sizeof(callLabel)) != 0;
        } else if (screen == Screen::CLOCK) {
            redraw = clockSynced != drawnClockSynced ||
                     (clockSynced && clockSecond != drawnClockSecond);
        }
        if (screen == Screen::SPLASH &&
            now - splashStartMs < SPLASH_ANIM_MS &&
            static_cast<int32_t>(now - splashNextMs) >= 0) {
            splashNextMs = now + SPLASH_FRAME_MS;
            redraw = true;
        }
        if (screen == Screen::CHARGING && chargeAnimDue) redraw = true;
        if (screen == Screen::NAV && navMorphActive &&
            static_cast<int32_t>(now - navMorphNextMs) >= 0) {
            redraw = true;
        }
        if (isStatusScreen(screen) && statusAnimActive &&
            static_cast<int32_t>(now - statusAnimNextMs) >= 0) {
            redraw = true;
        }
        if (batteryChanged) redraw = true;
        if (chargingChanged) redraw = true;
    }

    const bool screenChanged = screen != drawnScreen;
    if (!redraw) {
        // Sparkle animation only touches the outer ring between base redraws.
        if (chargeAnimDue && screen != Screen::CHARGING) drawRing(now);
        if (linkUp != drawnLink) {
            drawnLink = linkUp;
            Serial.printf("[lcd] link=%u\n", linkUp ? 1 : 0);
        }
        return;
    }

    drawnLink = linkUp;
    drawnScreen = screen;
    if (screenChanged) {
        Serial.printf("[lcd] screen=%s link=%u\n",
                      screenName(screen), linkUp ? 1 : 0);
    }
    const bool callChanged =
        callState != drawnCallState ||
        strncmp(callLabel, drawnCallLabel, sizeof(callLabel)) != 0;
    switch (screen) {
        case Screen::WAITING:
        case Screen::START_RECORDING:
        case Screen::START_JOURNEY:
        case Screen::JOURNEY_WAITING:
            if (screenChanged) {
                startStatusScreen(screen, now);
            } else {
                if (statusAnimActive) stepStatusScreen(now);
                if (batteryChanged) {
                    clearBatteryBadgeArea();
                    drawBatteryBadge();
                    drawRing(now);
                }
            }
            break;
        case Screen::NAV: {
            // Same-screen updates repaint only what changed; a screen
            // transition still paints the complete layout.
            if (!screenChanged) {
                updateNav(navManeuver, navDistance, navEta,
                          drawnManeuver, drawnDistance, drawnEta,
                          navRoad, roadChanged, batteryChanged, now);
                if (navMorphActive &&
                    static_cast<int32_t>(now - navMorphNextMs) >= 0) {
                    drawMorphFrame(now);
                }
            } else {
                drawNav(navManeuver, navDistance, navEta, navRoad, now);
            }
            drawnManeuver = navManeuver;
            drawnDistance = navDistance;
            drawnEta = navEta;
            break;
        }
        case Screen::CALL:
            if (screenChanged || callChanged || batteryChanged) {
                drawnCallState = callState;
                memcpy(drawnCallLabel, callLabel, sizeof(drawnCallLabel));
                drawCall(callState, callLabel, now);
            }
            break;
        case Screen::CLOCK:
            if (screenChanged || clockSynced != drawnClockSynced) {
                drawClock(clockSecond, now);
            } else {
                if (batteryChanged) {
                    clearBatteryBadgeArea();
                    drawBatteryBadge();
                    drawRing(now);
                }
                if (clockSynced && clockSecond != drawnClockSecond) {
                    drawClockTime(clockSecond);
                }
            }
            drawnClockSecond = clockSecond;
            drawnClockSynced = clockSynced;
            break;
        case Screen::SPLASH:
            splashNextMs = now + SPLASH_FRAME_MS;
            drawSplash(now - splashStartMs, screenChanged || batteryChanged,
                       now);
            break;
        case Screen::CHARGING:
            chargeAnimNextMs = now + CHARGE_ANIM_MS;
            drawChargingScreen(now, screenChanged);
            break;
        case Screen::NONE:
        default:
            break;
    }
    if (screen != Screen::CHARGING &&
        (chargeAnimDue || chargingChanged) && !screenChanged) {
        // Charging sparkles live on the ring only; leave the middle alone.
        drawRing(now);
    }
    drawnBatteryValid = batteryValid;
    drawnBatteryPercent = batteryPercent;
    drawnBatteryCharging = batteryCharging;
}

}  // namespace orbit::display
