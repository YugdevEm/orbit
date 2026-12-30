package com.yugdev.orbit.ble

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class OrbitProtocolTest {

    @Test
    fun navFrameIsThirteenBytesLittleEndian() {
        val state = NavigationState(Maneuver.SLIGHT_RIGHT, 650, 14)
        val bytes = OrbitProtocol.encodeNav(OrbitProtocol.TYPE_STATE, state, 0x01020304)

        assertEquals(13, bytes.size)
        assertEquals(0x4F, u8(bytes, 0))
        assertEquals(0x01, u8(bytes, 1))
        assertEquals(0x01, u8(bytes, 2))
        assertEquals(0x05, u8(bytes, 3))
        assertEquals(0x01, u8(bytes, 4))
        assertEquals(650, u16(bytes, 5))
        assertEquals(14, u16(bytes, 7))
        assertEquals(0x01020304, u32(bytes, 9))
    }

    @Test
    fun unknownDistanceAndEtaUseFfff() {
        val state = NavigationState(Maneuver.STRAIGHT)
        val bytes = OrbitProtocol.encodeNav(OrbitProtocol.TYPE_HEARTBEAT, state, 7)

        assertEquals(0xFFFF, u16(bytes, 5))
        assertEquals(0xFFFF, u16(bytes, 7))
        assertEquals(0x02, u8(bytes, 2))
    }

    @Test
    fun idleFrameClearsNavigatingFlag() {
        val state = NavigationState(Maneuver.NONE, navigating = false)
        val bytes = OrbitProtocol.encodeNav(OrbitProtocol.TYPE_IDLE, state, 8)

        assertEquals(0x03, u8(bytes, 2))
        assertEquals(0x00, u8(bytes, 4))
    }

    @Test
    fun roadFrameIsTwentyBytes() {
        val bytes = OrbitProtocol.encodeRoad("MG Road")
        assertEquals(20, bytes.size)
        assertEquals(0x4F, u8(bytes, 0))
        assertEquals(0x01, u8(bytes, 1))
        assertEquals(7, u8(bytes, 2))
        assertEquals("MG Road", String(bytes, 3, 7, Charsets.UTF_8))
        assertEquals(0, u8(bytes, 10))
    }

    @Test
    fun roadFrameTruncatesToSeventeenBytes() {
        val bytes = OrbitProtocol.encodeRoad("Very Long Road Name Indeed")
        assertEquals(20, bytes.size)
        assertEquals(OrbitProtocol.ROAD_LABEL_MAX, u8(bytes, 2))
        assertEquals("Very Long Road Na", String(bytes, 3, 17, Charsets.UTF_8))

        val empty = OrbitProtocol.encodeRoad("")
        assertEquals(0, u8(empty, 2))
    }

    @Test
    fun statusFrameDecodes() {
        val data = byteArrayOf(0x01, 0x00, 0x01, 0x01, 60, 0x34, 0x12, 0x00)
        val status = OrbitProtocol.decodeStatus(data)

        assertNotNull(status)
        status!!
        assertEquals(1, status.protocolVersion)
        assertEquals("0.1", status.firmware)
        assertTrue(status.displayReady)
        assertEquals(60, status.batteryPercent)
        assertEquals(0x1234, status.lastSeq)
    }

    @Test
    fun wrongStatusVersionIsRejected() {
        val data = byteArrayOf(0x02, 0x00, 0x01, 0x01, 60, 0x34, 0x12, 0x00)
        assertNull(OrbitProtocol.decodeStatus(data))
    }

    @Test
    fun shortStatusFrameIsRejected() {
        assertNull(OrbitProtocol.decodeStatus(byteArrayOf(0x01, 0x00, 0x01)))
    }

    private fun u8(bytes: ByteArray, index: Int): Int = bytes[index].toInt() and 0xFF

    private fun u16(bytes: ByteArray, index: Int): Int =
        u8(bytes, index) or (u8(bytes, index + 1) shl 8)

    private fun u32(bytes: ByteArray, index: Int): Int =
        u8(bytes, index) or
            (u8(bytes, index + 1) shl 8) or
            (u8(bytes, index + 2) shl 16) or
            (u8(bytes, index + 3) shl 24)
}
