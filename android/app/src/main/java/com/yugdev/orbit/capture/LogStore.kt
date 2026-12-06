package com.yugdev.orbit.capture

import android.content.Context
import android.os.Build
import android.os.PowerManager
import android.os.SystemClock
import android.service.notification.StatusBarNotification
import org.json.JSONObject
import java.io.BufferedWriter
import java.io.File
import java.io.FileOutputStream
import java.io.OutputStreamWriter
import java.text.SimpleDateFormat
import java.util.ArrayDeque
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

data class LogEntry(
    val time: String,
    val pkg: String,
    val title: String,
    val text: String,
    val iconHash: String,
    val ongoing: Boolean,
    val event: String?
)

/**
 * Owns the capture session: the NDJSON log, the icon folder, the in-memory
 * ring buffer used by the UI, and the export zip.
 */
object LogStore {

    private const val PREFS = "orbit"
    private const val KEY_RECORDING = "recording"
    private const val KEY_SESSION = "session_id"
    private const val KEY_AUDIO = "keep_alive_audio"
    private const val MAX_RECENT = 250
    private const val MAX_BYTES = 50L * 1024 * 1024

    private val io = Executors.newSingleThreadExecutor()
    private val lock = Any()

    private var writer: BufferedWriter? = null
    private var bytes = 0L
    private var capped = false

    @Volatile
    private var sessionDir: File? = null

    @Volatile
    var recordCount: Int = 0
        private set

    @Volatile
    var version: Int = 0
        private set

    private val recent = ArrayDeque<LogEntry>()

    private fun prefs(context: Context) =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun isRecording(context: Context): Boolean =
        prefs(context).getBoolean(KEY_RECORDING, false)

    fun sessionId(context: Context): String? =
        prefs(context).getString(KEY_SESSION, null)

    fun isAudioKeepAlive(context: Context): Boolean =
        prefs(context).getBoolean(KEY_AUDIO, true)

    fun setAudioKeepAlive(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_AUDIO, enabled).apply()
    }

    fun currentSessionDir(context: Context): File? {
        sessionDir?.let { return it }
        val id = sessionId(context) ?: return null
        return File(sessionsRoot(context), id)
    }

    private fun sessionsRoot(context: Context): File =
        File(context.getExternalFilesDir(null) ?: context.filesDir, "sessions")

    @Synchronized
    fun startSession(context: Context): String {
        val id = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
        val dir = File(sessionsRoot(context), id)
        File(dir, "icons").mkdirs()

        sessionDir = dir
        bytes = 0
        capped = false
        recordCount = 0
        synchronized(recent) { recent.clear() }
        version++

        prefs(context).edit()
            .putBoolean(KEY_RECORDING, true)
            .putString(KEY_SESSION, id)
            .apply()

        writeMeta(context, dir, id)

        io.execute {
            synchronized(lock) {
                closeWriterLocked()
                openWriterLocked(File(dir, "notifications.ndjson"))
            }
        }
        appendEvent(context, "session_start")
        return id
    }

    fun resumeSession(context: Context) {
        if (!isRecording(context)) return
        val id = sessionId(context) ?: return
        val dir = File(sessionsRoot(context), id)
        if (!dir.exists()) return
        sessionDir = dir
        File(dir, "icons").mkdirs()
        val file = File(dir, "notifications.ndjson")
        io.execute {
            synchronized(lock) {
                if (writer == null) {
                    recordCount = runCatching {
                        file.useLines { lines -> lines.count() }
                    }.getOrDefault(0)
                    openWriterLocked(file)
                    version++
                }
            }
        }
    }

    fun stopSession(context: Context) {
        val end = JSONObject()
            .put("type", "event")
            .put("event", "session_end")
        stamp(end)
        io.execute {
            synchronized(lock) {
                if (writer != null) {
                    writeLineLocked(end.toString())
                    closeWriterLocked()
                }
            }
        }
        prefs(context).edit().putBoolean(KEY_RECORDING, false).apply()
        version++
    }

    fun appendRecord(context: Context, record: JSONObject) {
        if (!isRecording(context)) return
        stamp(record)
        enqueue(record, summarize(record))
    }

    fun appendEvent(context: Context, event: String) {
        if (!isRecording(context) && event != "session_end") return
        val o = JSONObject()
            .put("type", "event")
            .put("event", event)
        stamp(o)
        enqueue(o, LogEntry(now(), "-", event, "", "", false, event))
    }

    /**
     * Writes a diagnostic record (heartbeat, screen transition) straight to the
     * NDJSON log. It deliberately does not touch the live UI list or the record
     * counter, so high-frequency heartbeats cannot push real posts out of the
     * RecyclerView.
     */
    fun appendDiagnostic(context: Context, record: JSONObject) {
        if (!isRecording(context)) return
        stamp(record)
        val line = record.toString()
        io.execute {
            synchronized(lock) { writeLineLocked(line) }
        }
    }

    fun appendRemoval(context: Context, sbn: StatusBarNotification) {
        if (!isRecording(context)) return
        val o = JSONObject()
            .put("type", "removed")
            .put("pkg", sbn.packageName)
            .put("id", sbn.id)
            .put("key", sbn.key)
        stamp(o)
        enqueue(o, LogEntry(now(), sbn.packageName, "notification removed", "", "", false, "removed"))
    }

    fun appendDumpError(context: Context, sbn: StatusBarNotification, error: Throwable) {
        if (!isRecording(context)) return
        val o = JSONObject()
            .put("type", "dump_error")
            .put("pkg", sbn.packageName)
            .put("id", sbn.id)
            .put("key", sbn.key)
            .put("error", error.javaClass.simpleName)
            .put("message", error.message?.take(1000) ?: JSONObject.NULL)
        stamp(o)
        enqueue(
            o,
            LogEntry(
                now(),
                sbn.packageName,
                "dump error",
                error.javaClass.simpleName,
                "",
                false,
                "dump_error"
            )
        )
    }

    fun recentSnapshot(): List<LogEntry> = synchronized(recent) { recent.toList() }

    fun exportZip(context: Context, session: String): File? {
        val dir = File(sessionsRoot(context), session)
        if (!dir.exists()) return null
        val outDir = File(context.cacheDir, "exports").apply { mkdirs() }
        val zip = File(outDir, "orbit-$session.zip")
        ZipOutputStream(FileOutputStream(zip).buffered()).use { zos ->
            dir.walkTopDown().filter { it.isFile }.forEach { file ->
                val name = file.relativeTo(dir).invariantSeparatorsPath
                zos.putNextEntry(ZipEntry(name))
                file.inputStream().buffered().use { it.copyTo(zos) }
                zos.closeEntry()
            }
        }
        return zip
    }

    private fun stamp(o: JSONObject) {
        o.put("ts", System.currentTimeMillis())
        o.put("elapsed", SystemClock.elapsedRealtime())
    }

    private fun enqueue(record: JSONObject, entry: LogEntry) {
        val line = record.toString()
        io.execute {
            synchronized(lock) { writeLineLocked(line) }
        }
        synchronized(recent) {
            recent.addFirst(entry)
            while (recent.size > MAX_RECENT) recent.removeLast()
        }
        recordCount++
        version++
    }

    private fun writeLineLocked(line: String) {
        if (capped) return
        val w = writer ?: return
        val size = line.toByteArray(Charsets.UTF_8).size
        if (bytes + size > MAX_BYTES) {
            capped = true
            runCatching {
                val cap = JSONObject()
                    .put("type", "event")
                    .put("event", "log_capped")
                stamp(cap)
                w.write(cap.toString())
                w.write("\n")
                w.flush()
            }
            return
        }
        runCatching {
            w.write(line)
            w.write("\n")
            w.flush()
            bytes += size + 1
        }
    }

    private fun openWriterLocked(file: File) {
        bytes = if (file.exists()) file.length() else 0L
        writer = BufferedWriter(
            OutputStreamWriter(FileOutputStream(file, true), Charsets.UTF_8)
        )
    }

    private fun closeWriterLocked() {
        runCatching {
            writer?.flush()
            writer?.close()
        }
        writer = null
    }

    private fun summarize(record: JSONObject): LogEntry {
        val small = record.optJSONObject("smallIcon")?.optString("hash").orEmpty()
        val large = record.optJSONObject("largeIcon")?.optString("hash").orEmpty()
        return LogEntry(
            time = now(),
            pkg = record.optString("pkg", "-"),
            title = record.optString("title", ""),
            text = record.optString("text", ""),
            iconHash = small.ifEmpty { large },
            ongoing = record.optBoolean("ongoing", false),
            event = null
        )
    }

    private fun now(): String =
        SimpleDateFormat("HH:mm:ss", Locale.US).format(Date())

    private fun writeMeta(context: Context, dir: File, id: String) {
        val o = JSONObject()
        o.put("session", id)
        o.put(
            "startedAt",
            SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssXXX", Locale.US).format(Date())
        )
        o.put("startedElapsed", SystemClock.elapsedRealtime())
        o.put("manufacturer", Build.MANUFACTURER)
        o.put("model", Build.MODEL)
        o.put("device", Build.DEVICE)
        o.put("androidRelease", Build.VERSION.RELEASE)
        o.put("sdk", Build.VERSION.SDK_INT)
        o.put("locale", Locale.getDefault().toLanguageTag())
        o.put("appVersion", appVersion(context))
        o.put("mapsVersion", packageVersion(context, "com.google.android.apps.maps"))
        o.put("mapsLiteVersion", packageVersion(context, "com.google.android.apps.mapslite"))
        o.put("batteryOptimized", isBatteryOptimized(context))
        runCatching { File(dir, "meta.json").writeText(o.toString(2)) }
    }

    private fun appVersion(context: Context): String = try {
        val info = context.packageManager.getPackageInfo(context.packageName, 0)
        "${info.versionName} (${info.longVersionCode})"
    } catch (_: Throwable) {
        "?"
    }

    private fun packageVersion(context: Context, pkg: String): Any = try {
        context.packageManager.getPackageInfo(pkg, 0).versionName ?: JSONObject.NULL
    } catch (_: Throwable) {
        JSONObject.NULL
    }

    private fun isBatteryOptimized(context: Context): Boolean {
        val pm = context.getSystemService(Context.POWER_SERVICE) as? PowerManager
            ?: return true
        return !pm.isIgnoringBatteryOptimizations(context.packageName)
    }
}
