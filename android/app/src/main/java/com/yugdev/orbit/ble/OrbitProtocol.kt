package com.yugdev.orbit.ble

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID

/**
 * Wire contract for the phone -> display link. Mirrors
 * firmware/include/orbit_protocol.h and docs/ble-protocol.md.
 */
object OrbitProtocol {

    val SERVICE_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000000")
    val NAV_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000001")
    val STATUS_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000002")
    val CONFIG_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000003")
    val CALL_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000004")
    val CMD_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000005")
    val APP_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000006")
    val TIME_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000007")
    val ROAD_UUID: UUID = UUID.fromString("4f524249-5400-4f52-4249-540000000008")

    val CCCD_UUID: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

    const val MAGIC = 0x4F
    const val VERSION = 0x01

    const val TYPE_STATE = 0x01
    const val TYPE_HEARTBEAT = 0x02
    const val TYPE_IDLE = 0x03

    const val FLAG_NAVIGATING = 0x01
    const val FLAG_STALE = 0x02
    const val FLAG_DEMO = 0x04

    const val UNKNOWN = 0xFFFF
    const val NAV_FRAME_LEN = 13
    const val STATUS_FRAME_LEN = 8

    // CALL characteristic (phone -> display): fixed 20 bytes, fits the default
    // ATT payload. The caller label is UTF-8, truncated on a character boundary.
    const val CALL_RINGING = 0x01
    const val CALL_ACTIVE = 0x02
    const val CALL_ENDED = 0x03
    const val CALL_FRAME_LEN = 20
    const val CALL_LABEL_MAX = 16

    // CMD characteristic (display -> phone): 8 bytes, indicated for reliability.
    const val CMD_DROP_CALL = 0x01
    const val CMD_FRAME_LEN = 8

    // APP characteristic (phone -> display): 8 bytes, recording + journey state.
    const val APP_FLAG_RECORDING = 0x01
    const val APP_FLAG_JOURNEY = 0x02
    const val APP_FRAME_LEN = 8

    // TIME characteristic (phone -> display): 8 bytes, UTC epoch seconds plus
    // the phone's current UTC offset in minutes (signed).
    const val TIME_FRAME_LEN = 8

    // ROAD characteristic (phone -> display): fixed 20 bytes, fits the default
    // ATT payload. The road name is UTF-8, truncated on a character boundary.
    const val ROAD_FRAME_LEN = 20
    const val ROAD_LABEL_MAX = 17

    fun encodeTime(epochSeconds: Long, tzOffsetMinutes: Int): ByteArray {
        val out = ByteArray(TIME_FRAME_LEN)
        out[0] = MAGIC.toByte()
        out[1] = VERSION.toByte()
        val epoch = (epochSeconds and 0xFFFFFFFFL).toInt()
        out[2] = (epoch and 0xFF).toByte()
        out[3] = ((epoch shr 8) and 0xFF).toByte()
        out[4] = ((epoch shr 16) and 0xFF).toByte()
        out[5] = ((epoch shr 24) and 0xFF).toByte()
        val tz = tzOffsetMinutes and 0xFFFF
        out[6] = (tz and 0xFF).toByte()
        out[7] = ((tz shr 8) and 0xFF).toByte()
        return out
    }

    /**
     * 13-byte NAV frame, little-endian:
     * magic, version, type, maneuver, flags, distance u16, eta u16, seq u32.
     */
    fun encodeNav(type: Int, state: NavigationState, seq: Int): ByteArray {
        val buffer = ByteBuffer.allocate(NAV_FRAME_LEN).order(ByteOrder.LITTLE_ENDIAN)
        buffer.put(MAGIC.toByte())
        buffer.put(VERSION.toByte())
        buffer.put(type.toByte())
        buffer.put(state.maneuver.code.toByte())
        var flags = 0
        if (state.navigating) flags = flags or FLAG_NAVIGATING
        if (state.stale) flags = flags or FLAG_STALE
        buffer.put(flags.toByte())
        buffer.putShort(wireDistance(state.distanceMeters))
        buffer.putShort(wireEta(state.etaMinutes))
        buffer.putInt(seq)
        return buffer.array()
    }

    fun decodeStatus(data: ByteArray): DisplayStatus? {
        if (data.size < STATUS_FRAME_LEN) return null
        val version = data[0].toInt() and 0xFF
        if (version != VERSION) return null
        val flags = data[3].toInt() and 0xFF
        return DisplayStatus(
            protocolVersion = version,
            firmwareMajor = data[1].toInt() and 0xFF,
            firmwareMinor = data[2].toInt() and 0xFF,
            displayReady = (flags and 0x01) != 0,
            bonded = (flags and 0x02) != 0,
            charging = (flags and 0x04) != 0,
            lowBattery = (flags and 0x08) != 0,
            batteryPercent = data[4].toInt() and 0xFF,
            lastSeq = (data[5].toInt() and 0xFF) or ((data[6].toInt() and 0xFF) shl 8)
        )
    }

    fun encodeRoad(label: String): ByteArray {
        val out = ByteArray(ROAD_FRAME_LEN)
        out[0] = MAGIC.toByte()
        out[1] = VERSION.toByte()
        val labelBytes = truncateUtf8(label.trim(), ROAD_LABEL_MAX)
        out[2] = labelBytes.size.toByte()
        labelBytes.copyInto(out, destinationOffset = 3)
        return out
    }

    fun encodeCall(type: Int, label: String): ByteArray {
        val out = ByteArray(CALL_FRAME_LEN)
        out[0] = MAGIC.toByte()
        out[1] = VERSION.toByte()
        out[2] = type.toByte()
        val labelBytes = truncateUtf8(label, CALL_LABEL_MAX)
        out[3] = labelBytes.size.toByte()
        labelBytes.copyInto(out, destinationOffset = 4)
        return out
    }

    fun encodeApp(recording: Boolean, journeyActive: Boolean, seq: Int): ByteArray {
        val out = ByteArray(APP_FRAME_LEN)
        out[0] = MAGIC.toByte()
        out[1] = VERSION.toByte()
        var flags = 0
        if (recording) flags = flags or APP_FLAG_RECORDING
        if (journeyActive) flags = flags or APP_FLAG_JOURNEY
        out[2] = flags.toByte()
        out[3] = 0
        out[4] = (seq and 0xFF).toByte()
        out[5] = ((seq shr 8) and 0xFF).toByte()
        out[6] = ((seq shr 16) and 0xFF).toByte()
        out[7] = ((seq shr 24) and 0xFF).toByte()
        return out
    }

    fun decodeApp(data: ByteArray): AppStateFrame? {
        if (data.size != APP_FRAME_LEN) return null
        if (u8(data, 0) != MAGIC || u8(data, 1) != VERSION) return null
        val flags = u8(data, 2)
        return AppStateFrame(
            recording = (flags and APP_FLAG_RECORDING) != 0,
            journeyActive = (flags and APP_FLAG_JOURNEY) != 0,
            seq = u8(data, 4) or
                (u8(data, 5) shl 8) or
                (u8(data, 6) shl 16) or
                (u8(data, 7) shl 24)
        )
    }

    fun decodeCmd(data: ByteArray): CommandFrame? {
        if (data.size != CMD_FRAME_LEN) return null
        if (u8(data, 0) != MAGIC || u8(data, 1) != VERSION) return null
        return CommandFrame(
            command = u8(data, 2),
            seq = u8(data, 4) or
                (u8(data, 5) shl 8) or
                (u8(data, 6) shl 16) or
                (u8(data, 7) shl 24)
        )
    }

    private fun truncateUtf8(text: String, maxBytes: Int): ByteArray {
        val bytes = text.toByteArray(Charsets.UTF_8)
        if (bytes.size <= maxBytes) return bytes
        var end = maxBytes
        while (end > 0 && (bytes[end].toInt() and 0xC0) == 0x80) end--
        return bytes.copyOf(end)
    }

    private fun u8(bytes: ByteArray, index: Int): Int = bytes[index].toInt() and 0xFF

    private fun wireDistance(meters: Int): Short =
        if (meters in 0..65534) meters.toShort() else UNKNOWN.toShort()

    private fun wireEta(minutes: Int): Short =
        if (minutes in 0..65534) minutes.toShort() else UNKNOWN.toShort()
}

data class CommandFrame(val command: Int, val seq: Int)

data class AppStateFrame(
    val recording: Boolean,
    val journeyActive: Boolean,
    val seq: Int
)
