package com.yugdev.orbit.ble

/**
 * Maneuver vocabulary shared with the display firmware. Values are wire
 * constants from docs/ble-protocol.md and must not be renumbered.
 */
enum class Maneuver(val code: Int, val label: String) {
    NONE(0x00, "none"),
    STRAIGHT(0x01, "straight"),
    LEFT(0x02, "left"),
    RIGHT(0x03, "right"),
    SLIGHT_LEFT(0x04, "slight left"),
    SLIGHT_RIGHT(0x05, "slight right"),
    SHARP_LEFT(0x06, "sharp left"),
    SHARP_RIGHT(0x07, "sharp right"),
    U_TURN(0x08, "u-turn"),
    ROUNDABOUT_1(0x09, "roundabout 1st exit"),
    ROUNDABOUT_2(0x0A, "roundabout 2nd exit"),
    ROUNDABOUT_3(0x0B, "roundabout 3rd exit"),
    ROUNDABOUT_OTHER(0x0C, "roundabout other exit"),
    MERGE(0x0D, "merge"),
    FORK_LEFT(0x0E, "fork left"),
    FORK_RIGHT(0x0F, "fork right"),
    HIGHWAY_ENTRANCE(0x10, "highway entrance"),
    HIGHWAY_EXIT(0x11, "highway exit"),
    ARRIVE(0x12, "arrive"),
    REROUTING(0x13, "rerouting"),
    OFF_ROUTE(0x14, "off route"),
    START_NAVIGATION(0x15, "start navigation"),
    DESTINATION(0x16, "destination"),

    // Google Maps does not name the U-turn direction in the notification
    // text. When the mirrored large icon can be read, send the exact side;
    // otherwise U_TURN (0x08) lets the display use its traffic-side default.
    U_TURN_LEFT(0x17, "u-turn left"),
    U_TURN_RIGHT(0x18, "u-turn right");

    companion object {
        fun fromCode(code: Int): Maneuver = entries.firstOrNull { it.code == code } ?: NONE
    }
}

const val UNKNOWN_DISTANCE = -1
const val UNKNOWN_ETA = -1

data class NavigationState(
    val maneuver: Maneuver,
    val distanceMeters: Int = UNKNOWN_DISTANCE,
    val etaMinutes: Int = UNKNOWN_ETA,
    val navigating: Boolean = true,
    val stale: Boolean = false,
    val roadName: String = ""
)

/** STATUS frame decoded from the display (8 bytes). */
data class DisplayStatus(
    val protocolVersion: Int,
    val firmwareMajor: Int,
    val firmwareMinor: Int,
    val displayReady: Boolean,
    val bonded: Boolean,
    val charging: Boolean,
    val lowBattery: Boolean,
    val batteryPercent: Int,
    val lastSeq: Int
) {
    val firmware: String get() = "$firmwareMajor.$firmwareMinor"
}
