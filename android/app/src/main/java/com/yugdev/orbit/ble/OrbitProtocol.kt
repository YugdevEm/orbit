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

    private fun wireDistance(meters: Int): Short =
        if (meters in 0..65534) meters.toShort() else UNKNOWN.toShort()

    private fun wireEta(minutes: Int): Short =
        if (minutes in 0..65534) minutes.toShort() else UNKNOWN.toShort()
}
