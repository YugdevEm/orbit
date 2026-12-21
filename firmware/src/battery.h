#pragma once

#include <stdint.h>

// 1S LiPo voltage monitor.
//
// The SuperMini exposes BAT+ / BAT- pads but not a documented battery-sense
// pin. Wire a 1:2 divider from BAT+ to ORBIT_BATTERY_ADC_PIN and set the pin /
// divider in platformio.ini. The percentage follows a typical Li-ion curve,
// not a straight 3.0-4.2 V line, so it stays useful on the flat middle part.
namespace orbit::battery {

void begin();
void update(uint32_t now);

bool valid();
uint8_t percent();
uint16_t millivolts();
uint16_t usbMillivolts();

// True when the 5V-pin sense divider reads USB power and the battery reading
// is valid. See README.md for the 4.7 kΩ / 7.5 kΩ divider into GPIO4.
bool charging();

// Serial test hook: force the charging UI on/off without applying USB power.
void setTestCharging(bool enabled);

}  // namespace orbit::battery
