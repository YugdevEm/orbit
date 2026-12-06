package com.yugdev.orbit.capture

import android.content.Context
import android.media.AudioAttributes
import android.media.MediaPlayer
import android.os.SystemClock
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Plays a looping silent WAV at volume 0.
 *
 * Aggressive OEM power managers (ColorOS/OxygenOS, MIUI, EMUI) freeze
 * background processes even when they hold a foreground service and a partial
 * wake lock. Keeping an audio stream active makes the process look like a media
 * app, which those managers leave alone. Nothing is audible: the samples are
 * all zero and the player volume is 0.
 */
class SilentAudio(private val context: Context) {

    private var player: MediaPlayer? = null
    private var lastFailure = 0L

    val isPlaying: Boolean
        get() = runCatching { player?.isPlaying == true }.getOrDefault(false)

    fun start() {
        if (isPlaying) return
        // Do not hammer the audio stack if playback is being rejected.
        if (SystemClock.elapsedRealtime() - lastFailure < RETRY_MS) return
        // Drop a paused/stale player before replacing it.
        player?.let { runCatching { it.release() } }
        player = null
        val file = runCatching { ensureSilentWav() }.getOrNull()
        if (file == null) {
            lastFailure = SystemClock.elapsedRealtime()
            return
        }
        val mp = MediaPlayer()
        runCatching {
            mp.setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build()
            )
            mp.setDataSource(file.absolutePath)
            mp.isLooping = true
            mp.prepare()
            mp.setVolume(0f, 0f)
            mp.start()
            player = mp
        }.onFailure {
            lastFailure = SystemClock.elapsedRealtime()
            runCatching { mp.release() }
            player = null
            // Regenerate a possibly corrupt cache file on the next attempt.
            file.delete()
        }
    }

    fun stop() {
        player?.let { mp ->
            runCatching { if (mp.isPlaying) mp.stop() }
            runCatching { mp.release() }
        }
        player = null
    }

    private fun ensureSilentWav(): File {
        val file = File(context.cacheDir, "orbit-silence.wav")
        if (file.exists() && file.length() > HEADER_BYTES) return file

        val sampleRate = 8000
        val dataSize = sampleRate * 2 // one second, 16-bit mono
        val buffer = ByteBuffer.allocate(HEADER_BYTES + dataSize)
            .order(ByteOrder.LITTLE_ENDIAN)

        buffer.put("RIFF".toByteArray(Charsets.US_ASCII))
        buffer.putInt(36 + dataSize)
        buffer.put("WAVE".toByteArray(Charsets.US_ASCII))
        buffer.put("fmt ".toByteArray(Charsets.US_ASCII))
        buffer.putInt(16)
        buffer.putShort(1) // PCM
        buffer.putShort(1) // mono
        buffer.putInt(sampleRate)
        buffer.putInt(sampleRate * 2) // byte rate
        buffer.putShort(2) // block align
        buffer.putShort(16) // bits per sample
        buffer.put("data".toByteArray(Charsets.US_ASCII))
        buffer.putInt(dataSize)
        // The remaining dataSize bytes are already zero (silence).

        file.writeBytes(buffer.array())
        return file
    }

    private companion object {
        const val HEADER_BYTES = 44
        const val RETRY_MS = 30_000L
    }
}
