#pragma once

#include <stdint.h>

// GC9A01 render (step 4).
//
// All drawing happens on the main loop: BLE callbacks only leave a request
// here, the same way the LED does, so nothing blocks the BLE host task.
namespace orbit::display {

// Initialises the panel over SPI and paints the splash (unless showSplash is
// false, e.g. for a low-battery boot straight to the shutdown screen). Safe to
// call once. Returns false if the panel did not come up; the rest of the
// firmware keeps working either way. `version` is shown on the splash, may be
// nullptr.
bool begin(const char* version, bool showSplash = true);

// Latest NAV frame. Called from the BLE write callback, so it only stores the
// values; render() draws them.
void requestNav(uint8_t maneuver, uint16_t distanceM, uint16_t etaMin, uint8_t flags);
void requestIdle();

// Destination road name shown as a small dim line below the distance on
// turn-like maneuvers. Pass an empty string to clear it. Safe to call from
// the BLE write callback.
void requestRoad(const char* label);

// App-level state: recording on/off and whether Maps has an ongoing journey.
// While recording+jouney are active, prior NAV data stays on screen across
// quiet periods; turning either off replaces it with a guidance screen.
void requestApp(bool recording, bool journeyActive);

// UTC epoch seconds + the phone's current UTC offset. The display keeps
// ticking locally after the sync, so the clock stays correct while the link is
// quiet. Safe to call from the BLE write callback.
void requestTime(uint32_t epochSeconds, int16_t tzOffsetMinutes);

// Physical button double press: toggle the full-screen local clock over the
// maps/status screens. Calls still override the clock.
void toggleClock();

// Serial glyph preview overrides the app state screen until cleared.
void setPreview(bool enabled);

// Call overlay (0x01 ringing, 0x02 active, 0x03 ended). While ringing/active
// the call screen overrides navigation; ended restores the latest NAV screen.
// Safe to call from the BLE write callback.
void requestCall(uint8_t type, const char* label);

// Full-screen "LOW BATTERY / CHARGE ME" screen shown just before shutdown.
void showLowBattery();

// Puts the panel into sleep before the MCU enters deep sleep.
void powerOff();

// Link state, from the BLE connect/disconnect callbacks.
void setLink(bool up);

// Draws anything that changed since the last call. Cheap when idle.
void render(uint32_t now);

}  // namespace orbit::display
