#pragma once

#include <stddef.h>
#include <stdint.h>

// Shared wire contract for the Orbit phone -> display link.
// Mirrors android/app/src/main/java/com/yugdev/orbit/ble/OrbitProtocol.kt.
namespace orbit {

constexpr char SERVICE_UUID[] = "4f524249-5400-4f52-4249-540000000000";
constexpr char NAV_UUID[] = "4f524249-5400-4f52-4249-540000000001";
constexpr char STATUS_UUID[] = "4f524249-5400-4f52-4249-540000000002";
constexpr char CONFIG_UUID[] = "4f524249-5400-4f52-4249-540000000003";

constexpr uint8_t MAGIC = 0x4F;    // 'O'
constexpr uint8_t VERSION = 0x01;

constexpr uint8_t TYPE_STATE = 0x01;
constexpr uint8_t TYPE_HEARTBEAT = 0x02;
constexpr uint8_t TYPE_IDLE = 0x03;

constexpr uint8_t FLAG_NAVIGATING = 1 << 0;
constexpr uint8_t FLAG_STALE = 1 << 1;
constexpr uint8_t FLAG_DEMO = 1 << 2;

constexpr size_t NAV_LEN = 13;
constexpr size_t STATUS_LEN = 8;

constexpr uint16_t UNKNOWN = 0xFFFF;

struct NavFrame {
    uint8_t type;
    uint8_t maneuver;
    uint8_t flags;
    uint16_t distanceM;
    uint16_t etaMin;
    uint32_t seq;
};

inline uint16_t readU16Le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readU32Le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline bool parseNav(const uint8_t* data, size_t len, NavFrame& out) {
    if (data == nullptr || len != NAV_LEN) return false;
    if (data[0] != MAGIC || data[1] != VERSION) return false;
    const uint8_t type = data[2];
    if (type != TYPE_STATE && type != TYPE_HEARTBEAT && type != TYPE_IDLE) return false;
    out.type = type;
    out.maneuver = data[3];
    out.flags = data[4];
    out.distanceM = readU16Le(data + 5);
    out.etaMin = readU16Le(data + 7);
    out.seq = readU32Le(data + 9);
    return true;
}

inline const char* maneuverName(uint8_t code) {
    switch (code) {
        case 0x00: return "none";
        case 0x01: return "straight";
        case 0x02: return "left";
        case 0x03: return "right";
        case 0x04: return "slight-left";
        case 0x05: return "slight-right";
        case 0x06: return "sharp-left";
        case 0x07: return "sharp-right";
        case 0x08: return "u-turn";
        case 0x09: return "roundabout-1";
        case 0x0A: return "roundabout-2";
        case 0x0B: return "roundabout-3";
        case 0x0C: return "roundabout-other";
        case 0x0D: return "merge";
        case 0x0E: return "fork-left";
        case 0x0F: return "fork-right";
        case 0x10: return "highway-entrance";
        case 0x11: return "highway-exit";
        case 0x12: return "arrive";
        case 0x13: return "rerouting";
        case 0x14: return "off-route";
        case 0x15: return "start-navigation";
        case 0x16: return "destination";
        default: return "unknown";
    }
}

}  // namespace orbit
