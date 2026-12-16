package com.yugdev.orbit.capture

import android.graphics.Bitmap

/**
 * Reads the direction out of Google Maps' U-turn glyph.
 *
 * Maps never writes "left" or "right" next to "Make a U-turn"; it mirrors the
 * large icon instead. A right U-turn has its return arm and arrowhead on the
 * right, a left U-turn is the mirror image. Comparing the ink mass of the
 * lower band (where the return arm lives) therefore identifies the side.
 *
 * Only the U-turn is decided this way. Other manoeuvres stay title-driven
 * because Maps sometimes reuses one glyph for different instructions.
 */
object ManeuverIcon {

    fun side(bitmap: Bitmap): String? {
        if (bitmap.width < 8 || bitmap.height < 8) return null
        val width = bitmap.width
        val height = bitmap.height
        val pixels = runCatching {
            IntArray(width * height).also {
                bitmap.getPixels(it, 0, width, 0, 0, width, height)
            }
        }.getOrNull() ?: return null
        return sideOf(width, height, pixels)
    }

    /**
     * Pure ARGB version, kept free of Android APIs so it can be unit tested.
     * Returns `"left"`, `"right"` or null when the glyph is symmetric or empty.
     */
    fun sideOf(width: Int, height: Int, argb: IntArray): String? {
        if (width < 8 || height < 8 || argb.size < width * height) return null

        var hasAlpha = false
        for (i in 0 until width * height) {
            if ((argb[i] ushr 24) and 0xFF < 250) {
                hasAlpha = true
                break
            }
        }

        // The loop is the strongest cue in the lower band; the top arc is
        // symmetric and the arrowhead tapers back towards the centre.
        val yStart = height * 3 / 10
        val yEnd = height * 8 / 10
        var left = 0L
        var right = 0L
        for (y in yStart until yEnd) {
            val row = y * width
            for (x in 0 until width) {
                val pixel = argb[row + x]
                val ink = if (hasAlpha) {
                    (pixel ushr 24) and 0xFF
                } else {
                    val r = (pixel shr 16) and 0xFF
                    val g = (pixel shr 8) and 0xFF
                    val b = pixel and 0xFF
                    (r * 299 + g * 587 + b * 114) / 1000
                }
                if (x < width / 2) left += ink else right += ink
            }
        }

        val total = left + right
        if (total < width.toLong() * height / 100) return null

        val bias = (right - left).toDouble() / total
        return when {
            bias > 0.05 -> "right"
            bias < -0.05 -> "left"
            else -> null
        }
    }
}
