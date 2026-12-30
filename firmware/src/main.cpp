// Orbit display firmware — steps 3-5 of the plan.
//
// ESP32-S3 SuperMini:
//   * blinks the onboard LED at boot;
//   * advertises the Orbit GATT service (128-bit UUID);
//   * logs every NAV frame it receives over USB serial;
//   * renders the maneuver on the GC9A01;
//   * answers with a STATUS notification carrying the accepted sequence.
//
// The serial log stays authoritative: the render is a copy of the same frame.
//
// Uses the Arduino core 4.x BLE library (BLE.h), not the retired BLEDevice.h.
//
// IMPORTANT: Android's system Bluetooth screen (Settings -> Bluetooth) is not
// a BLE client for custom services. Tapping Orbit-XXXX there bonds, opens a
// short GATT link, then drops it after a second or two because no system
// profile uses it. Use nRF Connect or the Orbit app to hold the link.

#include <Arduino.h>
#include <BLE.h>
#include <driver/rtc_io.h>
#include <esp_mac.h>
#include <esp_sleep.h>

#include "battery.h"
#include "display.h"
#include "orbit_protocol.h"

#ifndef ORBIT_LED_PIN
#define ORBIT_LED_PIN 48
#endif

#ifndef ORBIT_BUTTON_PIN
#define ORBIT_BUTTON_PIN 5
#endif

#ifndef ORBIT_CPU_MHZ
#define ORBIT_CPU_MHZ 80
#endif

#ifndef ORBIT_BLE_TX_POWER_DBM
#define ORBIT_BLE_TX_POWER_DBM -12
#endif

#ifndef ORBIT_BLE_ADV_MIN_MS
#define ORBIT_BLE_ADV_MIN_MS 500
#endif

#ifndef ORBIT_BLE_ADV_MAX_MS
#define ORBIT_BLE_ADV_MAX_MS 1000
#endif

#ifndef ORBIT_BLE_CONN_MIN_MS
#define ORBIT_BLE_CONN_MIN_MS 100
#endif

#ifndef ORBIT_BLE_CONN_MAX_MS
#define ORBIT_BLE_CONN_MAX_MS 200
#endif

#ifndef ORBIT_BLE_CONN_LATENCY
#define ORBIT_BLE_CONN_LATENCY 1
#endif

#ifndef ORBIT_BLE_CONN_TIMEOUT_MS
#define ORBIT_BLE_CONN_TIMEOUT_MS 8000
#endif

#ifndef ORBIT_LOW_BATTERY_MV
#define ORBIT_LOW_BATTERY_MV 3200
#endif

namespace {

constexpr char FIRMWARE_VERSION[] = "0.2.6";
constexpr uint8_t FW_MAJOR = 0;
constexpr uint8_t FW_MINOR = 2;

// BLE connection parameters are expressed in 1.25 ms units (interval) and
// 10 ms units (supervision timeout); the macros are in milliseconds.
constexpr uint16_t CONN_MIN_UNITS =
    static_cast<uint16_t>((ORBIT_BLE_CONN_MIN_MS * 4) / 5);
constexpr uint16_t CONN_MAX_UNITS =
    static_cast<uint16_t>((ORBIT_BLE_CONN_MAX_MS * 4) / 5);
constexpr uint16_t CONN_TIMEOUT_UNITS =
    static_cast<uint16_t>(ORBIT_BLE_CONN_TIMEOUT_MS / 10);
constexpr BLEConnParams LOW_POWER_CONN_PARAMS{
    CONN_MIN_UNITS,
    CONN_MAX_UNITS,
    static_cast<uint16_t>(ORBIT_BLE_CONN_LATENCY),
    CONN_TIMEOUT_UNITS,
};

// Wait until the phone has finished service discovery and its own connection
// priority request, then ask for the low-power parameters above.
constexpr uint32_t CONN_PARAM_REQUEST_DELAY_MS = 2000;
constexpr uint32_t CONN_PARAM_RETRY_MS = 2000;

// Shutdown threshold for the cell. 3.2 V suits the boosted 5 V path; the
// stock BAT60B + LDO path needs ~3.7 V (configured in platformio.ini).
constexpr uint16_t LOW_BATTERY_MV = ORBIT_LOW_BATTERY_MV;

// Matches the renderer's 8 s threshold; heartbeats arrive every 5 s.
constexpr uint32_t STALE_AFTER_MS = 8000;
constexpr uint32_t STATUS_PERIOD_MS = 2000;
// A link shorter than this is almost always the phone's system UI.
constexpr uint32_t SHORT_LINK_MS = 3000;
constexpr uint32_t BUTTON_DEBOUNCE_MS = 30;
// Two short releases inside this window are a double press (clock toggle).
constexpr uint32_t DOUBLE_PRESS_MS = 350;
// Hold longer than this to power off while ON, or to power on while OFF.
constexpr uint32_t LONG_PRESS_MS = 1200;

const BLEUUID SERVICE_UUID(orbit::SERVICE_UUID);
const BLEUUID NAV_UUID(orbit::NAV_UUID);
const BLEUUID STATUS_UUID(orbit::STATUS_UUID);
const BLEUUID CALL_UUID(orbit::CALL_UUID);
const BLEUUID CMD_UUID(orbit::CMD_UUID);
const BLEUUID APP_UUID(orbit::APP_UUID);
const BLEUUID TIME_UUID(orbit::TIME_UUID);
const BLEUUID ROAD_UUID(orbit::ROAD_UUID);

BLEServer server;
BLECharacteristic statusCharacteristic;
BLECharacteristic cmdCharacteristic;

volatile bool centralConnected = false;
volatile uint32_t lastSeq = 0;
volatile uint32_t lastFrameMs = 0;
volatile uint32_t frameCount = 0;
volatile uint32_t lastStaleLogMs = 0;
volatile uint32_t connectedSinceMs = 0;
volatile uint16_t connectedHandle = 0;
bool connParamsRequested = false;
uint32_t connParamsAttemptMs = 0;

// Icon preview mode: real frames keep streaming to the log, but the panel is
// held on a fixed glyph so every maneuver can be checked without Maps.
volatile bool previewMode = false;
uint8_t previewIndex = 0;
uint8_t lastManeuver = 0;
uint16_t lastDistance = orbit::UNKNOWN;
uint16_t lastEta = orbit::UNKNOWN;
bool haveFrame = false;

// Latest accepted call overlay state (0 when no call is shown).
volatile uint8_t activeCallType = 0;
uint32_t cmdSeq = 0;

// Button state machine (loop task only).
bool buttonLastRaw = false;
bool buttonStableDown = false;
uint32_t buttonRawChangeMs = 0;
uint32_t buttonDownMs = 0;
bool buttonLongFired = false;
uint8_t buttonClickCount = 0;
uint32_t buttonClickDeadlineMs = 0;

uint8_t statusBuffer[orbit::STATUS_LEN] = {0};
uint32_t lastStatusMs = 0;

// LED state shared between the BLE task (setters) and loop() (renderer).
volatile bool ledLinkOn = false;
volatile uint8_t pendingBlinks = 0;
bool ledBlinkPhaseOn = false;
uint8_t ledBlinksLeft = 0;
uint32_t ledNextMs = 0;

void led(bool on) { digitalWrite(ORBIT_LED_PIN, on ? HIGH : LOW); }

// Only used before the BLE stack starts; never call this from a callback.
void blinkBlocking(int times, int onMs = 60, int offMs = 60) {
    for (int i = 0; i < times; ++i) {
        led(true);
        delay(onMs);
        led(false);
        delay(offMs);
    }
}

// Callbacks run on the BLE host task and must not block, so they only leave a
// request here; loop() renders it.
void requestBlink(uint8_t times) { pendingBlinks = times; }

void serviceLed(uint32_t now) {
    if (pendingBlinks > 0 && ledBlinksLeft == 0) {
        ledBlinksLeft = pendingBlinks;
        pendingBlinks = 0;
        ledBlinkPhaseOn = false;
        ledNextMs = now;
    }
    if (ledBlinksLeft > 0) {
        if (static_cast<int32_t>(now - ledNextMs) >= 0) {
            ledBlinkPhaseOn = !ledBlinkPhaseOn;
            led(ledBlinkPhaseOn);
            if (!ledBlinkPhaseOn) --ledBlinksLeft;
            ledNextMs = now + 40;
        }
        return;
    }
    led(ledLinkOn);
}

bool buttonRawPressed() { return digitalRead(ORBIT_BUTTON_PIN) == LOW; }

[[noreturn]] void enterDeepSleep() {
    orbit::display::powerOff();
    Serial.println("[pwr] deep sleep; long-press button to wake");
    Serial.flush();
    // Do not arm a low-level wake while the same press is still held.
    const uint32_t waitStart = millis();
    while (buttonRawPressed() && millis() - waitStart < 15000) delay(10);
    pinMode(ORBIT_BUTTON_PIN, INPUT_PULLUP);
    const gpio_num_t pin = static_cast<gpio_num_t>(ORBIT_BUTTON_PIN);
    rtc_gpio_init(pin);
    rtc_gpio_set_direction(pin, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(pin);
    rtc_gpio_pulldown_dis(pin);
    esp_sleep_enable_ext0_wakeup(pin, 0);
    esp_deep_sleep_start();
}

bool batteryShutdownNeeded() {
    return orbit::battery::valid() && !orbit::battery::charging() &&
           orbit::battery::millivolts() <= LOW_BATTERY_MV;
}

[[noreturn]] void shutdownLowBattery() {
    Serial.printf("[pwr] low battery (%u mV); shutting down\n",
                  static_cast<unsigned>(orbit::battery::millivolts()));
    orbit::display::showLowBattery();
    Serial.flush();
    // Give the rider a moment to see the message before the panel clears.
    const uint32_t start = millis();
    while (millis() - start < 2000) delay(10);
    enterDeepSleep();
}

void sendDropCallCommand() {
    if (!centralConnected || !cmdCharacteristic) {
        Serial.println("[btn] drop call: phone not connected");
        return;
    }
    if (cmdCharacteristic.getSubscribedCount() == 0) {
        Serial.println("[btn] drop call: phone has not enabled CMD indications");
        return;
    }
    uint8_t frame[orbit::CMD_LEN];
    const uint32_t seq = ++cmdSeq;
    orbit::encodeCmd(orbit::CMD_DROP_CALL, seq, frame);
    cmdCharacteristic.setValue(frame, orbit::CMD_LEN);
    BTStatus status = cmdCharacteristic.indicate();
    Serial.printf("[btn] drop call -> CMD seq=%lu (%s)\n",
                  static_cast<unsigned long>(seq), status.toString());
}

void onShortPress() {
    if (activeCallType != 0) {
        Serial.println("[btn] short press during call");
        sendDropCallCommand();
    } else {
        Serial.println("[btn] short press ignored (no call on display)");
    }
}

void onDoublePress() {
    Serial.println("[btn] double press -> toggle clock");
    orbit::display::toggleClock();
}

[[noreturn]] void onLongPress() {
    Serial.println("[btn] long press -> power off");
    enterDeepSleep();
}

void updateButton(uint32_t now) {
    const bool raw = buttonRawPressed();

    // A pending single click is only resolved after the double-press window
    // expires without another press starting.
    if (buttonClickCount == 1 && !buttonStableDown && !raw &&
        static_cast<int32_t>(now - buttonClickDeadlineMs) >= 0) {
        buttonClickCount = 0;
        onShortPress();
    }

    if (raw != buttonLastRaw) {
        buttonLastRaw = raw;
        buttonRawChangeMs = now;
    }
    if (now - buttonRawChangeMs < BUTTON_DEBOUNCE_MS) return;

    if (raw && !buttonStableDown) {
        buttonStableDown = true;
        buttonDownMs = now;
        buttonLongFired = false;
    } else if (raw && buttonStableDown) {
        if (!buttonLongFired && now - buttonDownMs >= LONG_PRESS_MS) {
            buttonLongFired = true;
            onLongPress();
        }
    } else if (!raw && buttonStableDown) {
        buttonStableDown = false;
        if (!buttonLongFired) {
            if (activeCallType != 0) {
                // Call drop stays immediate: a second press is not needed.
                buttonClickCount = 0;
                onShortPress();
            } else if (buttonClickCount == 1) {
                buttonClickCount = 0;
                onDoublePress();
            } else {
                buttonClickCount = 1;
                buttonClickDeadlineMs = now + DOUBLE_PRESS_MS;
            }
        }
    }
}

const char* disconnectReasonName(uint8_t reason) {
    switch (reason) {
        case 0x05: return "authentication failure";
        case 0x06: return "PIN or key missing (stale bond?)";
        case 0x08: return "connection timeout";
        case 0x13: return "remote user terminated (the phone closed the link)";
        case 0x16: return "local host terminated";
        case 0x1A: return "unsupported remote feature";
        case 0x22: return "link-layer response timeout";
        case 0x3B: return "unacceptable connection parameters";
        case 0x3D: return "MIC failure (bad bond)";
        case 0x3E: return "failed to establish connection";
        default: return "HCI error code";
    }
}

void buildStatus() {
    statusBuffer[0] = orbit::VERSION;
    statusBuffer[1] = FW_MAJOR;
    statusBuffer[2] = FW_MINOR;
    const bool batteryOk = orbit::battery::valid();
    const uint8_t percent = orbit::battery::percent();
    uint8_t flags = 0;
    if (centralConnected) flags |= 0x01;  // display ready / link up
    // Bit2: USB power is present on the 5V sense divider and the battery
    // reading is valid, so the cell is expected to be on charge.
    if (orbit::battery::charging()) flags |= 0x04;
    if (batteryOk && percent <= 15) flags |= 0x08;  // low battery
    statusBuffer[3] = flags;
    statusBuffer[4] = batteryOk ? percent : 0xFF;  // 0xFF = unknown
    statusBuffer[5] = static_cast<uint8_t>(lastSeq & 0xFF);
    statusBuffer[6] = static_cast<uint8_t>((lastSeq >> 8) & 0xFF);
    statusBuffer[7] = 0x00;
}

void notifyStatus() {
    if (!centralConnected || !statusCharacteristic) return;
    // Notifications go out only to subscribed clients; skip the work (and the
    // library's "no subscriber" status) until nRF Connect enables STATUS.
    if (statusCharacteristic.getSubscribedCount() == 0) {
        lastStatusMs = millis();
        return;
    }
    buildStatus();
    statusCharacteristic.setValue(statusBuffer, orbit::STATUS_LEN);
    statusCharacteristic.notify();
    lastStatusMs = millis();
}

void onNavWrite(BLECharacteristic characteristic, const BLEConnInfo& connection) {
    size_t len = 0;
    const uint8_t* data = characteristic.getValue(&len);

    orbit::NavFrame frame;
    if (!orbit::parseNav(data, len, frame)) {
        Serial.printf("[nav] rejected from %s len=%u magic=%02X version=%02X\n",
                      connection.getAddress().toString().c_str(),
                      static_cast<unsigned>(len),
                      len > 0 ? data[0] : 0,
                      len > 1 ? data[1] : 0);
        return;
    }

    lastSeq = frame.seq;
    lastFrameMs = frame.type == orbit::TYPE_IDLE ? 0 : millis();
    frameCount = frameCount + 1;

    Serial.printf(
        "[nav] #%lu type=%u maneuver=0x%02X(%s) flags=0x%02X dist=%u eta=%u seq=%lu\n",
        static_cast<unsigned long>(frameCount),
        static_cast<unsigned>(frame.type),
        static_cast<unsigned>(frame.maneuver),
        orbit::maneuverName(frame.maneuver),
        static_cast<unsigned>(frame.flags),
        static_cast<unsigned>(frame.distanceM),
        static_cast<unsigned>(frame.etaMin),
        static_cast<unsigned long>(frame.seq));

    lastManeuver = frame.maneuver;
    lastDistance = frame.distanceM;
    lastEta = frame.etaMin;
    haveFrame = true;

    if (!previewMode) {
        if (frame.type == orbit::TYPE_IDLE) {
            orbit::display::requestIdle();
        } else {
            orbit::display::requestNav(frame.maneuver, frame.distanceM,
                                       frame.etaMin, frame.flags);
        }
    }

    notifyStatus();
}

void onCallWrite(BLECharacteristic characteristic, const BLEConnInfo& connection) {
    (void)connection;
    size_t len = 0;
    const uint8_t* data = characteristic.getValue(&len);

    orbit::CallFrame frame;
    if (!orbit::parseCall(data, len, frame)) {
        Serial.printf("[call] rejected len=%u magic=%02X version=%02X\n",
                      static_cast<unsigned>(len),
                      len > 0 ? data[0] : 0,
                      len > 1 ? data[1] : 0);
        return;
    }

    activeCallType = frame.type == orbit::CALL_ENDED ? 0 : frame.type;
    Serial.printf("[call] state=%s labelLen=%u label=\"",
                  orbit::callTypeName(frame.type),
                  static_cast<unsigned>(frame.labelLen));
    for (uint8_t i = 0; i < frame.labelLen; ++i) {
        const unsigned char c = static_cast<unsigned char>(frame.label[i]);
        if (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') {
            Serial.print(static_cast<char>(c));
        } else {
            Serial.printf("\\x%02X", c);
        }
    }
    Serial.println("\"");
    orbit::display::requestCall(frame.type, frame.label);
}

void onAppWrite(BLECharacteristic characteristic, const BLEConnInfo& connection) {
    (void)connection;
    size_t len = 0;
    const uint8_t* data = characteristic.getValue(&len);

    orbit::AppFrame frame;
    if (!orbit::parseApp(data, len, frame)) {
        Serial.printf("[app] rejected len=%u magic=%02X version=%02X\n",
                      static_cast<unsigned>(len),
                      len > 0 ? data[0] : 0,
                      len > 1 ? data[1] : 0);
        return;
    }

    Serial.printf("[app] recording=%u journey=%u flags=0x%02X seq=%lu\n",
                  frame.recording() ? 1 : 0,
                  frame.journeyActive() ? 1 : 0,
                  static_cast<unsigned>(frame.flags),
                  static_cast<unsigned long>(frame.seq));
    orbit::display::requestApp(frame.recording(), frame.journeyActive());
}

void onTimeWrite(BLECharacteristic characteristic, const BLEConnInfo& connection) {
    (void)connection;
    size_t len = 0;
    const uint8_t* data = characteristic.getValue(&len);

    orbit::TimeFrame frame;
    if (!orbit::parseTime(data, len, frame)) {
        Serial.printf("[time] rejected len=%u magic=%02X version=%02X\n",
                      static_cast<unsigned>(len),
                      len > 0 ? data[0] : 0,
                      len > 1 ? data[1] : 0);
        return;
    }

    Serial.printf("[time] epoch=%lu tz=%d min\n",
                  static_cast<unsigned long>(frame.epochSeconds),
                  static_cast<int>(frame.tzOffsetMinutes));
    orbit::display::requestTime(frame.epochSeconds, frame.tzOffsetMinutes);
}

void onRoadWrite(BLECharacteristic characteristic, const BLEConnInfo& connection) {
    (void)connection;
    size_t len = 0;
    const uint8_t* data = characteristic.getValue(&len);

    orbit::RoadFrame frame;
    if (!orbit::parseRoad(data, len, frame)) {
        Serial.printf("[road] rejected len=%u magic=%02X version=%02X\n",
                      static_cast<unsigned>(len),
                      len > 0 ? data[0] : 0,
                      len > 1 ? data[1] : 0);
        return;
    }

    Serial.printf("[road] labelLen=%u label=\"",
                  static_cast<unsigned>(frame.labelLen));
    for (uint8_t i = 0; i < frame.labelLen; ++i) {
        const unsigned char c = static_cast<unsigned char>(frame.label[i]);
        if (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') {
            Serial.print(static_cast<char>(c));
        } else {
            Serial.printf("\\x%02X", c);
        }
    }
    Serial.println("\"");
    orbit::display::requestRoad(frame.label);
}

}  // namespace

void setup() {
    // 80 MHz is the lowest clock that keeps BLE and native USB working and is
    // the single biggest firmware-only average-current saving.
    setCpuFrequencyMhz(ORBIT_CPU_MHZ);
    pinMode(ORBIT_LED_PIN, OUTPUT);
    led(false);
    pinMode(ORBIT_BUTTON_PIN, INPUT_PULLUP);

    const esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
    const bool wokeByButton = wakeCause == ESP_SLEEP_WAKEUP_EXT0;
    if (wokeByButton) {
        // Deep-sleep wake happens on the press edge. Only stay on if the rider
        // keeps holding for the same long-press threshold used to power off.
        const uint32_t pressStart = millis();
        while (millis() - pressStart < LONG_PRESS_MS) {
            if (!buttonRawPressed()) {
                Serial.begin(115200);
                Serial.println("[btn] released before long press; staying off");
                Serial.flush();
                enterDeepSleep();
            }
            delay(10);
        }
        buttonLastRaw = true;
        buttonStableDown = true;
        buttonRawChangeMs = pressStart;
        buttonDownMs = pressStart;
        buttonLongFired = true;
    }

    Serial.begin(115200);
    const uint32_t start = millis();
    while (!Serial && millis() - start < 1500) {
        delay(10);
    }

    Serial.println();
    Serial.printf("Orbit display firmware %s (CPU %u MHz)\n", FIRMWARE_VERSION,
                  static_cast<unsigned>(getCpuFrequencyMhz()));
    if (!wokeByButton) {
        buttonLastRaw = buttonRawPressed();
        buttonRawChangeMs = millis();
        buttonStableDown = false;
        buttonLongFired = false;
    }
    blinkBlocking(3, 120, 120);

    orbit::battery::begin();
    // Finish one 17-sample (~0.45 s) battery window before touching the panel
    // or starting the BLE radio, so a nearly empty cell shuts down cleanly
    // instead of browning out during BLE init.
    const uint32_t batteryProbeStart = millis();
    while (millis() - batteryProbeStart < 800) {
        orbit::battery::update(millis());
        if (orbit::battery::valid()) break;
        delay(10);
    }
    const bool lowAtBoot = batteryShutdownNeeded();

    const bool lcdOk = orbit::display::begin(FIRMWARE_VERSION, !lowAtBoot);
    Serial.printf("[lcd] GC9A01 %s (SCLK 12, MOSI 11, CS 10, DC 9, RST 8)\n",
                  lcdOk ? "ready" : "init FAILED");
    if (lowAtBoot) {
        shutdownLowBattery();
    }

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_BT);
    char name[16];
    snprintf(name, sizeof(name), "Orbit-%02X%02X", mac[4], mac[5]);

    BTStatus initStatus = BLE.begin(name);
    if (!initStatus) {
        Serial.printf("[ble] init failed: %s\n", initStatus.toString());
        while (true) {
            blinkBlocking(1, 500, 500);
        }
    }
    BLE.setPower(ORBIT_BLE_TX_POWER_DBM);
    Serial.printf("[ble] tx power %d dBm\n",
                  static_cast<int>(BLE.getPower()));

    server = BLE.createServer();
    if (!server) {
        Serial.println("[ble] createServer failed");
        while (true) {
            blinkBlocking(1, 500, 500);
        }
    }

    server.onConnect([](BLEServer s, const BLEConnInfo& connection) {
        (void)s;
        centralConnected = true;
        connectedSinceMs = millis();
        connectedHandle = connection.getHandle();
        connParamsRequested = false;
        connParamsAttemptMs = 0;
        Serial.printf("[ble] central connected: %s (MTU %u, bonded=%d, encrypted=%d)\n",
                      connection.getAddress().toString().c_str(),
                      static_cast<unsigned>(connection.getMTU()),
                      connection.isBonded(),
                      connection.isEncrypted());
        orbit::display::setLink(true);
        requestBlink(2);
    });

    server.onDisconnect([](BLEServer s, const BLEConnInfo& connection, uint8_t reason) {
        const uint32_t linkMs = millis() - connectedSinceMs;
        centralConnected = false;
        connectedHandle = 0;
        connParamsRequested = false;
        lastFrameMs = 0;
        Serial.printf("[ble] central disconnected: %s (0x%02X) after %lu ms\n",
                      disconnectReasonName(reason),
                      static_cast<unsigned>(reason),
                      static_cast<unsigned long>(linkMs));
        (void)connection;
        if (linkMs < SHORT_LINK_MS && reason == 0x13) {
            Serial.println("[ble] hint: a short 0x13 drop is normal when the phone's");
            Serial.println("[ble] system Bluetooth screen connected. Use nRF Connect");
            Serial.println("[ble] (or the Orbit app) and keep its device page open.");
        }
        activeCallType = 0;
        orbit::display::requestCall(orbit::CALL_ENDED, "");
        orbit::display::requestRoad("");
        orbit::display::setLink(false);
        s.startAdvertising();
        requestBlink(3);
    });

    server.onMtuChanged([](BLEServer s, const BLEConnInfo& connection, uint16_t mtu) {
        (void)s;
        Serial.printf("[ble] MTU now %u for %s\n",
                      static_cast<unsigned>(mtu),
                      connection.getAddress().toString().c_str());
    });

    server.onConnParamsUpdate([](BLEServer s, const BLEConnInfo& connection) {
        (void)s;
        const unsigned intervalUnits = connection.getInterval();
        const unsigned intervalMs = (intervalUnits * 5u) / 4u;
        Serial.printf("[ble] conn params: interval=%u (~%u ms), latency=%u, timeout=%u ms\n",
                      intervalUnits, intervalMs,
                      static_cast<unsigned>(connection.getLatency()),
                      static_cast<unsigned>(connection.getSupervisionTimeout()) * 10u);
    });

    BLESecurity security = BLE.getSecurity();
    if (security) {
        security.onAuthenticationComplete([](const BLEConnInfo& connection, bool success) {
            Serial.printf("[ble] pairing %s for %s (bonded=%d, encrypted=%d)\n",
                          success ? "ok" : "FAILED",
                          connection.getAddress().toString().c_str(),
                          connection.isBonded(),
                          connection.isEncrypted());
        });
    }

    BLEService service = server.createService(SERVICE_UUID);
    if (!service) {
        Serial.println("[ble] createService failed");
        while (true) {
            blinkBlocking(2, 300, 300);
        }
    }

    BLECharacteristic nav = service.createCharacteristic(
        NAV_UUID, BLEProperty::Write, BLEPermission::WriteOpen);
    if (!nav) {
        Serial.println("[ble] NAV characteristic failed");
        while (true) {
            blinkBlocking(2, 300, 300);
        }
    }
    nav.onWrite(onNavWrite);

    statusCharacteristic = service.createCharacteristic(
        STATUS_UUID,
        BLEProperty::Read | BLEProperty::Notify,
        BLEPermission::ReadOpen);
    if (!statusCharacteristic) {
        Serial.println("[ble] STATUS characteristic failed");
        while (true) {
            blinkBlocking(3, 300, 300);
        }
    }
    buildStatus();
    statusCharacteristic.setValue(statusBuffer, orbit::STATUS_LEN);

    BLECharacteristic call = service.createCharacteristic(
        CALL_UUID, BLEProperty::Write, BLEPermission::WriteOpen);
    if (!call) {
        Serial.println("[ble] CALL characteristic failed");
        while (true) {
            blinkBlocking(3, 300, 300);
        }
    }
    call.onWrite(onCallWrite);

    cmdCharacteristic = service.createCharacteristic(
        CMD_UUID, BLEProperty::Indicate, BLEPermission::None);
    if (!cmdCharacteristic) {
        Serial.println("[ble] CMD characteristic failed");
        while (true) {
            blinkBlocking(3, 300, 300);
        }
    }

    BLECharacteristic app = service.createCharacteristic(
        APP_UUID, BLEProperty::Write, BLEPermission::WriteOpen);
    if (!app) {
        Serial.println("[ble] APP characteristic failed");
        while (true) {
            blinkBlocking(3, 300, 300);
        }
    }
    app.onWrite(onAppWrite);

    BLECharacteristic time = service.createCharacteristic(
        TIME_UUID, BLEProperty::Write, BLEPermission::WriteOpen);
    if (!time) {
        Serial.println("[ble] TIME characteristic failed");
        while (true) {
            blinkBlocking(3, 300, 300);
        }
    }
    time.onWrite(onTimeWrite);

    BLECharacteristic road = service.createCharacteristic(
        ROAD_UUID, BLEProperty::Write, BLEPermission::WriteOpen);
    if (!road) {
        Serial.println("[ble] ROAD characteristic failed");
        while (true) {
            blinkBlocking(3, 300, 300);
        }
    }
    road.onWrite(onRoadWrite);

    BTStatus serverStatus = server.start();
    if (!serverStatus) {
        Serial.printf("[ble] server start failed: %s\n", serverStatus.toString());
        while (true) {
            blinkBlocking(3, 300, 300);
        }
    }

    BLEAdvertising advertising = BLE.getAdvertising();
    advertising.addServiceUUID(SERVICE_UUID);
    advertising.setScanResponse(true);
    advertising.setInterval(ORBIT_BLE_ADV_MIN_MS, ORBIT_BLE_ADV_MAX_MS);
    advertising.setMinPreferred(CONN_MIN_UNITS);
    advertising.setMaxPreferred(CONN_MAX_UNITS);
    Serial.printf("[ble] advertising interval %u-%u ms\n",
                  static_cast<unsigned>(ORBIT_BLE_ADV_MIN_MS),
                  static_cast<unsigned>(ORBIT_BLE_ADV_MAX_MS));
    BTStatus advertisingStatus = advertising.start();
    if (!advertisingStatus) {
        Serial.printf("[ble] advertising failed: %s\n", advertisingStatus.toString());
        while (true) {
            blinkBlocking(3, 300, 300);
        }
    }

    Serial.printf("[ble] advertising as %s\n", name);
    Serial.printf("[ble] service %s\n", orbit::SERVICE_UUID);
    Serial.println("[ble] use nRF Connect or the Orbit app, not Android Settings");
    Serial.println("[ble] write 13 bytes to NAV; status is notified on ...0002");
    Serial.println("[ble] write 20 bytes to CALL ...0004; CMD ...0005 indicates button events");
    Serial.println("[ble] write 8 bytes to APP ...0006 (recording + active Maps journey)");
    Serial.println("[ble] write 20 bytes to ROAD ...0008 (road name for the current turn)");
    Serial.println("[ble] press 'b' + Enter in this monitor to erase stored bonds");
    Serial.println("[lcd] 'n' previews glyphs, 'q' live, 'c' toggles test call, 'd' simulates short press, 'k' toggles clock, 'g' test charging, 's' battery diagnostics, 'p' probe ADC pins");
}

void loop() {
    const uint32_t now = millis();

    serviceLed(now);
    updateButton(now);
    orbit::battery::update(now);
    if (batteryShutdownNeeded()) {
        shutdownLowBattery();
    }

    // Ask the phone for the low-power connection parameters once the link has
    // settled (after service discovery / its own priority request).
    if (centralConnected && connectedHandle != 0) {
        if (!connParamsRequested &&
            now - connectedSinceMs >= CONN_PARAM_REQUEST_DELAY_MS &&
            (connParamsAttemptMs == 0 ||
             now - connParamsAttemptMs >= CONN_PARAM_RETRY_MS)) {
            connParamsAttemptMs = now;
            BTStatus status = server.updateConnParams(connectedHandle,
                                                       LOW_POWER_CONN_PARAMS);
            Serial.printf("[ble] request low-power conn params (%u-%u ms): %s\n",
                          static_cast<unsigned>(ORBIT_BLE_CONN_MIN_MS),
                          static_cast<unsigned>(ORBIT_BLE_CONN_MAX_MS),
                          status.toString());
            if (status) connParamsRequested = true;
        }
    } else {
        connParamsRequested = false;
    }

    orbit::display::render(now);

    // Signed on purpose: a NAV write can land on the BLE task after `now` was
    // captured, which makes lastFrameMs briefly newer than now.
    const int32_t sinceFrame = static_cast<int32_t>(now - lastFrameMs);
    if (centralConnected && lastFrameMs != 0 &&
        sinceFrame > static_cast<int32_t>(STALE_AFTER_MS) &&
        now - lastStaleLogMs > STALE_AFTER_MS) {
        lastStaleLogMs = now;
        Serial.printf("[nav] stale: no frame for %ld ms (last seq %lu)\n",
                      static_cast<long>(sinceFrame),
                      static_cast<unsigned long>(lastSeq));
    }

    if (centralConnected && now - lastStatusMs > STATUS_PERIOD_MS) {
        notifyStatus();
    }

    // Serial commands: 'b' clears bonds, 'n' previews the next maneuver glyph,
    // 'q' returns the panel to live frames.
    if (Serial.available()) {
        const int c = Serial.read();
        if (c == 'b' || c == 'B') {
            BLESecurity security = BLE.getSecurity();
            if (security) {
                BTStatus status = security.deleteAllBonds();
                Serial.printf("[ble] bonds cleared: %s\n", status.toString());
            }
        } else if (c == 'n' || c == 'N') {
            static const uint8_t previews[] = {
                0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12,
                0x13, 0x14, 0x15, 0x16, 0x17, 0x18};
            const uint8_t code = previews[previewIndex % sizeof(previews)];
            ++previewIndex;
            previewMode = true;
            Serial.printf("[lcd] preview 0x%02X (%s) - 'n' next, 'q' live\n",
                          static_cast<unsigned>(code),
                          orbit::maneuverName(code));
            orbit::display::setPreview(true);
            orbit::display::requestNav(code, 250, 12, orbit::FLAG_NAVIGATING);
        } else if (c == 'q' || c == 'Q') {
            previewMode = false;
            previewIndex = 0;
            orbit::display::setPreview(false);
            Serial.println("[lcd] preview off, live frames again");
            if (haveFrame) {
                orbit::display::requestNav(lastManeuver, lastDistance, lastEta,
                                           orbit::FLAG_NAVIGATING);
            }
        } else if (c == 'c' || c == 'C') {
            if (activeCallType == 0) {
                activeCallType = orbit::CALL_RINGING;
                orbit::display::requestCall(orbit::CALL_RINGING, "TEST CALLER");
                Serial.println("[lcd] test call ringing - 'c' again to end, 'd' drops");
            } else {
                activeCallType = 0;
                orbit::display::requestCall(orbit::CALL_ENDED, "");
                Serial.println("[lcd] test call ended");
            }
        } else if (c == 'd' || c == 'D') {
            onShortPress();
        } else if (c == 'k' || c == 'K') {
            orbit::display::toggleClock();
            Serial.println("[lcd] serial clock toggle");
        } else if (c == 't' || c == 'T') {
            orbit::display::requestTime(45296UL, 0);
            Serial.println("[lcd] test time 12:34:56");
        } else if (c == 'g' || c == 'G') {
            static bool testCharging = false;
            testCharging = !testCharging;
            orbit::battery::setTestCharging(testCharging);
        } else if (c == 's' || c == 'S') {
            Serial.printf("[bat] valid=%u percent=%u battery=%u mV usb=%u mV charging=%u\n",
                          orbit::battery::valid() ? 1 : 0,
                          static_cast<unsigned>(orbit::battery::percent()),
                          static_cast<unsigned>(orbit::battery::millivolts()),
                          static_cast<unsigned>(orbit::battery::usbMillivolts()),
                          orbit::battery::charging() ? 1 : 0);
        } else if (c == 'p' || c == 'P') {
            // Probe the free ADC1 pins plus the charge-sense pin (4) to find
            // which physical pin actually carries each divider. A floating pin
            // reads a low, noisy mV; a wired divider pin sits steady.
            Serial.println("[bat] ADC probe on free pins + GPIO4:");
            const int pins[] = {1, 2, 3, 4, 6, 7};
            for (const int gpio : pins) {
                pinMode(gpio, gpio == 4 ? INPUT_PULLDOWN : INPUT);
                analogSetPinAttenuation(gpio, ADC_11db);
                uint32_t sumMv = 0;
                uint16_t minMv = 0xFFFF;
                uint16_t maxMv = 0;
                for (int i = 0; i < 16; ++i) {
                    const uint16_t mv =
                        static_cast<uint16_t>(analogReadMilliVolts(gpio));
                    sumMv += mv;
                    if (mv < minMv) minMv = mv;
                    if (mv > maxMv) maxMv = mv;
                }
                const uint16_t avgMv = static_cast<uint16_t>(sumMv / 16);
                if (gpio == 4) {
                    Serial.printf("[bat] GPIO4: %u mV avg, spread %u mV (USB sense)\n",
                                  static_cast<unsigned>(avgMv),
                                  static_cast<unsigned>(maxMv - minMv));
                } else {
                    Serial.printf("[bat] GPIO%d: %u mV avg, spread %u mV, x2 -> %u mV\n",
                                  gpio,
                                  static_cast<unsigned>(avgMv),
                                  static_cast<unsigned>(maxMv - minMv),
                                  static_cast<unsigned>(
                                      static_cast<float>(avgMv) * 2.0f + 0.5f));
                }
            }
            pinMode(4, INPUT_PULLDOWN);
            analogSetPinAttenuation(4, ADC_11db);
        }
    }

    delay(10);
}
