// Orbit display firmware — step 3/5 of the plan.
//
// ESP32-S3 SuperMini:
//   * blinks the onboard LED at boot;
//   * advertises the Orbit GATT service (128-bit UUID);
//   * logs every NAV frame it receives over USB serial;
//   * answers with a STATUS notification carrying the accepted sequence.
//
// The GC9A01 render comes next (step 4). Nothing here depends on it.
//
// Uses the Arduino core 4.x BLE library (BLE.h), not the retired BLEDevice.h.
//
// IMPORTANT: Android's system Bluetooth screen (Settings -> Bluetooth) is not
// a BLE client for custom services. Tapping Orbit-XXXX there bonds, opens a
// short GATT link, then drops it after a second or two because no system
// profile uses it. Use nRF Connect or the Orbit app to hold the link.

#include <Arduino.h>
#include <BLE.h>
#include <esp_mac.h>

#include "orbit_protocol.h"

#ifndef ORBIT_LED_PIN
#define ORBIT_LED_PIN 48
#endif

namespace {

constexpr char FIRMWARE_VERSION[] = "0.1.1";
constexpr uint8_t FW_MAJOR = 0;
constexpr uint8_t FW_MINOR = 1;

// A frame older than this is stale; the display will dim once it exists.
constexpr uint32_t STALE_AFTER_MS = 5000;
constexpr uint32_t STATUS_PERIOD_MS = 2000;
// A link shorter than this is almost always the phone's system UI.
constexpr uint32_t SHORT_LINK_MS = 3000;

const BLEUUID SERVICE_UUID(orbit::SERVICE_UUID);
const BLEUUID NAV_UUID(orbit::NAV_UUID);
const BLEUUID STATUS_UUID(orbit::STATUS_UUID);

BLEServer server;
BLECharacteristic statusCharacteristic;

volatile bool centralConnected = false;
volatile uint32_t lastSeq = 0;
volatile uint32_t lastFrameMs = 0;
volatile uint32_t frameCount = 0;
volatile uint32_t lastStaleLogMs = 0;
volatile uint32_t connectedSinceMs = 0;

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
    uint8_t flags = 0;
    if (centralConnected) flags |= 0x01;  // display ready / link up
    statusBuffer[3] = flags;
    statusBuffer[4] = 0xFF;  // battery unknown: dev board is USB powered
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
    lastFrameMs = millis();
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

    notifyStatus();
}

}  // namespace

void setup() {
    pinMode(ORBIT_LED_PIN, OUTPUT);
    led(false);

    Serial.begin(115200);
    const uint32_t start = millis();
    while (!Serial && millis() - start < 1500) {
        delay(10);
    }

    Serial.println();
    Serial.printf("Orbit display firmware %s\n", FIRMWARE_VERSION);
    blinkBlocking(3, 120, 120);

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
        Serial.printf("[ble] central connected: %s (MTU %u, bonded=%d, encrypted=%d)\n",
                      connection.getAddress().toString().c_str(),
                      static_cast<unsigned>(connection.getMTU()),
                      connection.isBonded(),
                      connection.isEncrypted());
        requestBlink(2);
    });

    server.onDisconnect([](BLEServer s, const BLEConnInfo& connection, uint8_t reason) {
        const uint32_t linkMs = millis() - connectedSinceMs;
        centralConnected = false;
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
        s.startAdvertising();
        requestBlink(3);
    });

    server.onMtuChanged([](BLEServer s, const BLEConnInfo& connection, uint16_t mtu) {
        (void)s;
        Serial.printf("[ble] MTU now %u for %s\n",
                      static_cast<unsigned>(mtu),
                      connection.getAddress().toString().c_str());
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
    Serial.println("[ble] press 'b' + Enter in this monitor to erase stored bonds");
}

void loop() {
    const uint32_t now = millis();

    serviceLed(now);

    if (centralConnected && lastFrameMs != 0 &&
        now - lastFrameMs > STALE_AFTER_MS &&
        now - lastStaleLogMs > STALE_AFTER_MS) {
        lastStaleLogMs = now;
        Serial.printf("[nav] stale: no frame for %lu ms (last seq %lu)\n",
                      static_cast<unsigned long>(now - lastFrameMs),
                      static_cast<unsigned long>(lastSeq));
    }

    if (centralConnected && now - lastStatusMs > STATUS_PERIOD_MS) {
        notifyStatus();
    }

    // Type 'b' in the serial monitor to drop stale bonds (NVS survives reflash).
    if (Serial.available()) {
        const int c = Serial.read();
        if (c == 'b' || c == 'B') {
            BLESecurity security = BLE.getSecurity();
            if (security) {
                BTStatus status = security.deleteAllBonds();
                Serial.printf("[ble] bonds cleared: %s\n", status.toString());
            }
        }
    }

    delay(10);
}
