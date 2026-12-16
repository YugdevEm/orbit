package com.yugdev.orbit

import android.Manifest
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat
import com.yugdev.orbit.ble.BleLink
import com.yugdev.orbit.capture.LogStore
import com.yugdev.orbit.capture.SilentAudio
import com.yugdev.orbit.journey.JourneyMonitor
import org.json.JSONObject

/**
 * Keeps the capture process at foreground priority for the length of a ride
 * and gives the rider a visible recording indicator.
 *
 * Two mechanisms fight OEM process freezers:
 *  - a partial wake lock keeps the CPU out of suspend;
 *  - a looping silent audio track (volume 0) makes the process look like a
 *    media app, which ColorOS/OxygenOS do not freeze.
 *
 * A heartbeat record is written every few seconds. A gap in the heartbeat is
 * exactly a window where the OS suspended the process, so the next ride can be
 * diagnosed from the log alone.
 */
class RecordingService : Service() {

    private var wakeLock: PowerManager.WakeLock? = null
    private var audio: SilentAudio? = null
    private var screenReceiver: BroadcastReceiver? = null

    private val handler = Handler(Looper.getMainLooper())

    private val heartbeat = object : Runnable {
        override fun run() {
            if (!LogStore.isRecording(this@RecordingService)) {
                stopSelf()
                return
            }
            // The OEM may drop the lock without freezing us; take it back.
            if (wakeLock?.isHeld != true) acquireWakeLock()
            applyAudioPreference()
            LogStore.appendDiagnostic(this@RecordingService, heartbeatRecord())
            // Reconcile with the notification centre in case an OEM skipped a
            // post/remove callback while the screen was off.
            LoggerService.syncJourney()
            BleLink.sendHeartbeat()
            handler.postDelayed(this, HEARTBEAT_MS)
        }
    }

    override fun onCreate() {
        super.onCreate()
        createChannel()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent == null && !LogStore.isRecording(this)) {
            stopSelf()
            return START_NOT_STICKY
        }

        return when (intent?.action) {
            ACTION_STOP -> {
                LogStore.stopSession(this)
                BleLink.offerAppState(false, JourneyMonitor.isActive)
                BleLink.sendIdle()
                stopKeepAlive()
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf()
                START_NOT_STICKY
            }

            else -> {
                if (LogStore.isRecording(this)) {
                    LogStore.resumeSession(this)
                } else {
                    LogStore.startSession(this)
                }
                startForegroundCompat()
                acquireWakeLock()
                applyAudioPreference()
                BleLink.resume(this)
                LoggerService.captureActive()
                BleLink.offerAppState(
                    LogStore.isRecording(this),
                    JourneyMonitor.isActive
                )
                registerScreenReceiver()
                handler.removeCallbacks(heartbeat)
                handler.post(heartbeat)
                START_STICKY
            }
        }
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        // Keep recording when the user swipes the app away.
        LogStore.appendDiagnostic(
            this,
            JSONObject().put("type", "event").put("event", "task_removed")
        )
        super.onTaskRemoved(rootIntent)
    }

    override fun onDestroy() {
        stopKeepAlive()
        super.onDestroy()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    private fun stopKeepAlive() {
        handler.removeCallbacks(heartbeat)
        unregisterScreenReceiver()
        audio?.stop()
        audio = null
        releaseWakeLock()
    }

    /**
     * Screen-off is the normal riding state. Without a wake lock the CPU can
     * suspend and notification callbacks are delivered in multi-minute bursts,
     * which is useless for a live display.
     */
    private fun acquireWakeLock() {
        if (wakeLock?.isHeld == true) return
        val power = getSystemService(PowerManager::class.java)
        wakeLock = power
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "Orbit:recording")
            .apply {
                setReferenceCounted(false)
                runCatching { acquire() }
            }
    }

    private fun releaseWakeLock() {
        wakeLock?.let { if (it.isHeld) it.release() }
        wakeLock = null
    }

    private fun applyAudioPreference() {
        if (!LogStore.isAudioKeepAlive(this)) {
            audio?.stop()
            return
        }
        if (audio == null) audio = SilentAudio(this)
        audio?.start()
    }

    private fun heartbeatRecord(): JSONObject {
        val power = getSystemService(PowerManager::class.java)
        val battery = getSystemService(BatteryManager::class.java)
        return JSONObject()
            .put("type", "event")
            .put("event", "heartbeat")
            .put("screenOn", power?.isInteractive ?: false)
            .put("wakeLock", wakeLock?.isHeld == true)
            .put("audio", audio?.isPlaying == true)
            .put(
                "battery",
                battery?.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY) ?: -1
            )
            .put("charging", battery?.isCharging ?: false)
            .put("powerSave", power?.isPowerSaveMode ?: false)
    }

    private fun registerScreenReceiver() {
        if (screenReceiver != null) return
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context?, intent: Intent?) {
                val event = when (intent?.action) {
                    Intent.ACTION_SCREEN_OFF -> "screen_off"
                    Intent.ACTION_SCREEN_ON -> "screen_on"
                    else -> return
                }
                if (event == "screen_off") acquireWakeLock()
                LogStore.appendDiagnostic(
                    this@RecordingService,
                    JSONObject().put("type", "event").put("event", event)
                )
            }
        }
        val filter = IntentFilter().apply {
            addAction(Intent.ACTION_SCREEN_OFF)
            addAction(Intent.ACTION_SCREEN_ON)
        }
        runCatching {
            ContextCompat.registerReceiver(
                this,
                receiver,
                filter,
                ContextCompat.RECEIVER_NOT_EXPORTED
            )
        }
        screenReceiver = receiver
    }

    private fun unregisterScreenReceiver() {
        screenReceiver?.let { runCatching { unregisterReceiver(it) } }
        screenReceiver = null
    }

    private fun startForegroundCompat() {
        val notification = buildNotification()
        if (Build.VERSION.SDK_INT < 29) {
            startForeground(NOTIFICATION_ID, notification)
            return
        }
        runCatching {
            startForeground(NOTIFICATION_ID, notification, foregroundServiceTypes())
        }.recoverCatching {
            if (Build.VERSION.SDK_INT >= 34) {
                // Fall back if the media type is rejected on this build.
                startForeground(
                    NOTIFICATION_ID,
                    notification,
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE
                )
            } else {
                throw it
            }
        }.getOrThrow()
    }

    /**
     * The service keeps the CPU alive (media playback) and owns the BLE link.
     * Android 14 rejects a declared type whose runtime permission is missing,
     * so only add `connectedDevice` once Bluetooth permission is granted.
     */
    private fun foregroundServiceTypes(): Int {
        var types = ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK
        val bluetoothGranted = if (Build.VERSION.SDK_INT >= 31) {
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) ==
                PackageManager.PERMISSION_GRANTED
        } else {
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH) ==
                PackageManager.PERMISSION_GRANTED
        }
        if (bluetoothGranted) {
            types = types or ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE
        }
        return types
    }

    private fun buildNotification(): Notification {
        val open = PendingIntent.getActivity(
            this,
            0,
            Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
        val session = LogStore.sessionId(this) ?: "unknown"
        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_stat_orbit)
            .setContentTitle(getString(R.string.recording_title))
            .setContentText(getString(R.string.recording_text, session))
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(open)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .build()
    }

    private fun createChannel() {
        val manager = getSystemService(NotificationManager::class.java)
        val channel = NotificationChannel(
            CHANNEL_ID,
            getString(R.string.recording_channel),
            NotificationManager.IMPORTANCE_LOW
        ).apply {
            description = getString(R.string.recording_channel_desc)
            setShowBadge(false)
        }
        manager.createNotificationChannel(channel)
    }

    companion object {
        const val ACTION_START = "com.yugdev.orbit.action.START"
        const val ACTION_STOP = "com.yugdev.orbit.action.STOP"
        private const val CHANNEL_ID = "recording"
        private const val NOTIFICATION_ID = 1001
        private const val HEARTBEAT_MS = 5_000L
    }
}
