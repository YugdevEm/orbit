package com.yugdev.orbit.ble

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test

class OrbitProtocolCallTest {

    @Test
    fun callFrameCarriesTypeAndUtf8Label() {
        val bytes = OrbitProtocol.encodeCall(OrbitProtocol.CALL_RINGING, "Asha Rao")

        assertEquals(20, bytes.size)
        assertEquals(0x4F, u8(bytes, 0))
        assertEquals(0x01, u8(bytes, 1))
        assertEquals(0x01, u8(bytes, 2))
        assertEquals(8, u8(bytes, 3))
        assertEquals("Asha Rao", String(bytes, 4, 8, Charsets.UTF_8))
    }

    @Test
    fun callLabelStopsBeforeSplittingUtf8Character() {
        val label = "A".repeat(15) + "\u00E9" // 15 + 2 bytes; 16th byte splits é
        val bytes = OrbitProtocol.encodeCall(OrbitProtocol.CALL_ACTIVE, label)

        assertEquals(20, bytes.size)
        assertEquals(15, u8(bytes, 3))
        assertEquals("A".repeat(15), String(bytes, 4, 15, Charsets.UTF_8))
    }

    @Test
    fun emptyCallLabelIsValid() {
        val bytes = OrbitProtocol.encodeCall(OrbitProtocol.CALL_ENDED, "")
        assertEquals(0, u8(bytes, 3))
    }

    @Test
    fun cmdFrameDecodesCommandAndSequence() {
        val data = byteArrayOf(0x4F, 0x01, 0x01, 0x00, 0x78, 0x56, 0x34, 0x12)
        val frame = OrbitProtocol.decodeCmd(data)

        assertNotNull(frame)
        assertEquals(OrbitProtocol.CMD_DROP_CALL, frame!!.command)
        assertEquals(0x12345678, frame.seq)
    }

    @Test
    fun cmdFrameRejectsBadMagicVersionAndLength() {
        assertNull(OrbitProtocol.decodeCmd(byteArrayOf(0x00, 0x01, 0x01, 0x00, 1, 0, 0, 0)))
        assertNull(OrbitProtocol.decodeCmd(byteArrayOf(0x4F, 0x02, 0x01, 0x00, 1, 0, 0, 0)))
        assertNull(OrbitProtocol.decodeCmd(byteArrayOf(0x4F, 0x01, 0x01, 0x00, 1, 0, 0)))
        assertNull(OrbitProtocol.decodeCmd(ByteArray(9)))
    }

    @Test
    fun appFrameCarriesRecordingAndJourneyFlags() {
        val bytes = OrbitProtocol.encodeApp(recording = true, journeyActive = true, seq = 0x12345678)

        assertEquals(8, bytes.size)
        assertEquals(0x4F, u8(bytes, 0))
        assertEquals(0x01, u8(bytes, 1))
        assertEquals(0x03, u8(bytes, 2))
        assertEquals(0x00, u8(bytes, 3))
        assertEquals(0x12345678, u8(bytes, 4) or (u8(bytes, 5) shl 8) or
            (u8(bytes, 6) shl 16) or (u8(bytes, 7) shl 24))

        val decoded = OrbitProtocol.decodeApp(bytes)!!
        assertEquals(true, decoded.recording)
        assertEquals(true, decoded.journeyActive)
        assertEquals(0x12345678, decoded.seq)
    }

    @Test
    fun appFrameDistinguishesOffAndNoJourney() {
        val off = OrbitProtocol.decodeApp(OrbitProtocol.encodeApp(false, true, 1))!!
        assertEquals(false, off.recording)
        assertEquals(true, off.journeyActive)

        val noJourney = OrbitProtocol.decodeApp(OrbitProtocol.encodeApp(true, false, 2))!!
        assertEquals(true, noJourney.recording)
        assertEquals(false, noJourney.journeyActive)
    }

    @Test
    fun appFrameRejectsWrongLengthVersionAndMagic() {
        assertNull(OrbitProtocol.decodeApp(ByteArray(7)))
        assertNull(OrbitProtocol.decodeApp(ByteArray(9)))
        assertNull(OrbitProtocol.decodeApp(byteArrayOf(0x00, 0x01, 0x03, 0, 1, 0, 0, 0)))
        assertNull(OrbitProtocol.decodeApp(byteArrayOf(0x4F, 0x02, 0x03, 0, 1, 0, 0, 0)))
    }

    @Test
    fun timeFrameCarriesUtcEpochAndSignedOffset() {
        val bytes = OrbitProtocol.encodeTime(1_700_000_000L, 330)

        assertEquals(8, bytes.size)
        assertEquals(0x4F, u8(bytes, 0))
        assertEquals(0x01, u8(bytes, 1))
        val epoch = u8(bytes, 2) or (u8(bytes, 3) shl 8) or
            (u8(bytes, 4) shl 16) or (u8(bytes, 5) shl 24)
        assertEquals(1_700_000_000, epoch)
        val tz = u8(bytes, 6) or (u8(bytes, 7) shl 8)
        assertEquals(330, tz.toShort().toInt())
    }

    @Test
    fun timeFrameEncodesNegativeOffsetTwosComplement() {
        val bytes = OrbitProtocol.encodeTime(12_345L, -300)
        val tz = (u8(bytes, 6) or (u8(bytes, 7) shl 8)).toShort()
        assertEquals(-300, tz.toInt())
    }

    private fun u8(bytes: ByteArray, index: Int): Int = bytes[index].toInt() and 0xFF
}
