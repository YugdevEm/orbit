package com.yugdev.orbit.capture

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class ManeuverIconTest {

    private fun image(
        width: Int = 40,
        height: Int = 40,
        transparent: Boolean = true,
        ink: (x: Int, y: Int) -> Boolean
    ): IntArray {
        val blank = if (transparent) 0x00000000 else 0xFF000000.toInt()
        val mark = 0xFFFFFFFF.toInt()
        return IntArray(width * height) { i ->
            val x = i % width
            val y = i / width
            if (ink(x, y)) mark else blank
        }
    }

    @Test
    fun heavierReturnArmReadsRight() {
        val pixels = image { x, y ->
            y in 12..31 && (x in 8..10 || x in 24..34)
        }
        assertEquals("right", ManeuverIcon.sideOf(40, 40, pixels))
    }

    @Test
    fun mirrorReadsLeft() {
        val pixels = image { x, y ->
            y in 12..31 && (x in 5..15 || x in 29..31)
        }
        assertEquals("left", ManeuverIcon.sideOf(40, 40, pixels))
    }

    @Test
    fun symmetricGlyphIsAmbiguous() {
        val pixels = image { x, y ->
            y in 12..31 && (x in 8..12 || x in 28..32)
        }
        assertNull(ManeuverIcon.sideOf(40, 40, pixels))
    }

    @Test
    fun opaqueIconUsesLuminance() {
        val pixels = image(transparent = false) { x, y ->
            y in 12..31 && (x in 8..10 || x in 24..34)
        }
        assertEquals("right", ManeuverIcon.sideOf(40, 40, pixels))
    }

    @Test
    fun emptyIconIsAmbiguous() {
        assertNull(ManeuverIcon.sideOf(40, 40, IntArray(40 * 40)))
    }
}
