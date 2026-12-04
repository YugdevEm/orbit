package com.yugdev.orbit.capture

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Color
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.security.MessageDigest
import java.util.concurrent.ConcurrentHashMap

data class IconInfo(
    val sha256: String,
    val dhash: String,
    val width: Int,
    val height: Int,
    val fileName: String
)

/**
 * Saves each distinct icon once per session and gives it two identities:
 * an exact SHA-256 and a normalised 8x8 perceptual hash. The exact hash is
 * for dedupe; the perceptual hash is what lets the same arrow survive
 * different densities and sizes.
 */
object IconStore {

    private val saved = ConcurrentHashMap<String, IconInfo>()

    fun save(context: Context, bitmap: Bitmap, source: String): IconInfo {
        val dir = LogStore.currentSessionDir(context)
            ?.let { File(it, "icons") }
            ?: File(context.cacheDir, "icons")
        dir.mkdirs()

        val png = bitmap.toPng()
        val sha = sha256(png)
        val key = "${dir.absolutePath}|$sha"
        saved[key]?.let { return it }

        val name = sha.take(16) + ".png"
        val file = File(dir, name)
        if (!file.exists()) {
            runCatching { FileOutputStream(file).use { it.write(png) } }
        }

        val info = IconInfo(
            sha256 = sha,
            dhash = dHash(bitmap, useAlpha = source == "small"),
            width = bitmap.width,
            height = bitmap.height,
            fileName = "icons/$name"
        )
        saved[key] = info
        return info
    }

    private fun Bitmap.toPng(): ByteArray {
        val out = ByteArrayOutputStream()
        compress(Bitmap.CompressFormat.PNG, 100, out)
        return out.toByteArray()
    }

    private fun sha256(bytes: ByteArray): String {
        val digest = MessageDigest.getInstance("SHA-256").digest(bytes)
        return buildString(digest.size * 2) {
            for (b in digest) append("%02x".format(b.toInt() and 0xff))
        }
    }

    private fun dHash(bitmap: Bitmap, useAlpha: Boolean): String {
        val width = 9
        val height = 8
        val small = Bitmap.createScaledBitmap(bitmap, width, height, true)
        var bits = 0L
        var bit = 0
        for (y in 0 until height) {
            for (x in 0 until width - 1) {
                val left = pixelValue(small, x, y, useAlpha)
                val right = pixelValue(small, x + 1, y, useAlpha)
                if (left > right) bits = bits or (1L shl bit)
                bit++
            }
        }
        if (small !== bitmap) small.recycle()
        return java.lang.Long.toHexString(bits).padStart(16, '0')
    }

    private fun pixelValue(bitmap: Bitmap, x: Int, y: Int, useAlpha: Boolean): Int {
        val color = bitmap.getPixel(x, y)
        return if (useAlpha) {
            Color.alpha(color)
        } else {
            (Color.red(color) * 299 + Color.green(color) * 587 + Color.blue(color) * 114) / 1000
        }
    }
}
