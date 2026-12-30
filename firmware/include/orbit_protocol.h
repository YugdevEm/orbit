#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Shared wire contract for the Orbit phone -> display link.
// Mirrors android/app/src/main/java/com/yugdev/orbit/ble/OrbitProtocol.kt.
namespace orbit {

constexpr char SERVICE_UUID[] = "4f524249-5400-4f52-4249-540000000000";
constexpr char NAV_UUID[] = "4f524249-5400-4f52-4249-540000000001";
constexpr char STATUS_UUID[] = "4f524249-5400-4f52-4249-540000000002";
constexpr char CONFIG_UUID[] = "4f524249-5400-4f52-4249-540000000003";
constexpr char CALL_UUID[] = "4f524249-5400-4f52-4249-540000000004";
constexpr char CMD_UUID[] = "4f524249-5400-4f52-4249-540000000005";
constexpr char APP_UUID[] = "4f524249-5400-4f52-4249-540000000006";
constexpr char TIME_UUID[] = "4f524249-5400-4f52-4249-540000000007";
constexpr char ROAD_UUID[] = "4f524249-5400-4f52-4249-540000000008";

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

// CALL characteristic (phone -> display): fixed 20 bytes, so it fits the
// default ATT payload without MTU negotiation.
constexpr uint8_t CALL_RINGING = 0x01;
constexpr uint8_t CALL_ACTIVE = 0x02;
constexpr uint8_t CALL_ENDED = 0x03;
constexpr size_t CALL_LEN = 20;
constexpr size_t CALL_LABEL_MAX = 16;

// CMD characteristic (display -> phone): 8 bytes, indicated so the phone's
// GATT stack acknowledges delivery.
constexpr uint8_t CMD_DROP_CALL = 0x01;
constexpr size_t CMD_LEN = 8;

// APP characteristic (phone -> display): recording + active Maps journey.
constexpr uint8_t APP_FLAG_RECORDING = 1 << 0;
constexpr uint8_t APP_FLAG_JOURNEY = 1 << 1;
constexpr size_t APP_LEN = 8;

// TIME characteristic (phone -> display): UTC epoch seconds plus the phone's
// current UTC offset. The display ticks the clock locally from this snapshot.
constexpr size_t TIME_LEN = 8;

// ROAD characteristic (phone -> display): destination road name, fixed 20
// bytes. Same 20-byte footprint as CALL so no MTU negotiation is needed. An
// empty label clears the road line.
constexpr size_t ROAD_LEN = 20;
constexpr size_t ROAD_LABEL_MAX = 17;

constexpr uint16_t UNKNOWN = 0xFFFF;

struct NavFrame {
    uint8_t type;
    uint8_t maneuver;
    uint8_t flags;
    uint16_t distanceM;
    uint16_t etaMin;
    uint32_t seq;
};

struct CallFrame {
    uint8_t type;
    uint8_t labelLen;
    char label[CALL_LABEL_MAX + 1];
};

struct AppFrame {
    uint8_t flags;
    uint32_t seq;
    bool recording() const { return (flags & APP_FLAG_RECORDING) != 0; }
    bool journeyActive() const { return (flags & APP_FLAG_JOURNEY) != 0; }
};

struct TimeFrame {
    uint32_t epochSeconds;
    int16_t tzOffsetMinutes;
};

struct RoadFrame {
    uint8_t labelLen;
    char label[ROAD_LABEL_MAX + 1];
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

inline bool parseCall(const uint8_t* data, size_t len, CallFrame& out) {
    if (data == nullptr || len != CALL_LEN) return false;
    if (data[0] != MAGIC || data[1] != VERSION) return false;
    const uint8_t type = data[2];
    if (type != CALL_RINGING && type != CALL_ACTIVE && type != CALL_ENDED) return false;
    const uint8_t labelLen = data[3];
    if (labelLen > CALL_LABEL_MAX) return false;
    out.type = type;
    out.labelLen = labelLen;
    if (labelLen > 0) memcpy(out.label, data + 4, labelLen);
    out.label[labelLen] = '\0';
    return true;
}

inline bool parseApp(const uint8_t* data, size_t len, AppFrame& out) {
    if (data == nullptr || len != APP_LEN) return false;
    if (data[0] != MAGIC || data[1] != VERSION) return false;
    out.flags = data[2];
    out.seq = readU32Le(data + 4);
    return true;
}

inline bool parseTime(const uint8_t* data, size_t len, TimeFrame& out) {
    if (data == nullptr || len != TIME_LEN) return false;
    if (data[0] != MAGIC || data[1] != VERSION) return false;
    out.epochSeconds = readU32Le(data + 2);
    out.tzOffsetMinutes = static_cast<int16_t>(readU16Le(data + 6));
    return true;
}

inline bool parseRoad(const uint8_t* data, size_t len, RoadFrame& out) {
    if (data == nullptr || len != ROAD_LEN) return false;
    if (data[0] != MAGIC || data[1] != VERSION) return false;
    const uint8_t labelLen = data[2];
    if (labelLen > ROAD_LABEL_MAX) return false;
    out.labelLen = labelLen;
    if (labelLen > 0) memcpy(out.label, data + 3, labelLen);
    out.label[labelLen] = '\0';
    return true;
}

inline const char* callTypeName(uint8_t type) {
    switch (type) {
        case CALL_RINGING: return "ringing";
        case CALL_ACTIVE: return "active";
        case CALL_ENDED: return "ended";
        default: return "unknown";
    }
}

inline size_t encodeCmd(uint8_t command, uint32_t seq, uint8_t* out) {
    out[0] = MAGIC;
    out[1] = VERSION;
    out[2] = command;
    out[3] = 0x00;
    out[4] = static_cast<uint8_t>(seq & 0xFF);
    out[5] = static_cast<uint8_t>((seq >> 8) & 0xFF);
    out[6] = static_cast<uint8_t>((seq >> 16) & 0xFF);
    out[7] = static_cast<uint8_t>((seq >> 24) & 0xFF);
    return CMD_LEN;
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
        // 0x08 is the fallback when the phone cannot read the icon; these two
        // carry the side Maps showed.
        case 0x17: return "u-turn-left";
        case 0x18: return "u-turn-right";
        default: return "unknown";
    }
}

}  // namespace orbit
