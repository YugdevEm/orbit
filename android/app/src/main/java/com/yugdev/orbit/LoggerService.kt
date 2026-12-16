package com.yugdev.orbit

import android.content.ComponentName
import android.app.Notification
import android.content.Context
import android.service.notification.NotificationListenerService
import android.service.notification.StatusBarNotification
import com.yugdev.orbit.ble.BleLink
import com.yugdev.orbit.call.CallMonitor
import com.yugdev.orbit.capture.LogStore
import com.yugdev.orbit.capture.NotificationDumper
import com.yugdev.orbit.journey.JourneyMonitor
import com.yugdev.orbit.journey.JourneyNotification

/**
 * The system binds this once the user grants notification access. It is the
 * only source of navigation data for the whole project, so it deliberately
 * does very little: filter, dump, queue.
 */
class LoggerService : NotificationListenerService() {

    override fun onListenerConnected() {
        super.onListenerConnected()
        instance = this
        LogStore.resumeSession(this)
        LogStore.appendEvent(this, "listener_connected")
        captureActiveNow()
    }

    override fun onListenerDisconnected() {
        if (instance === this) instance = null
        LogStore.appendEvent(this, "listener_disconnected")
        super.onListenerDisconnected()
    }

    override fun onDestroy() {
        if (instance === this) instance = null
        super.onDestroy()
    }

    /** Reconciles the Maps journey flag from the notification centre. */
    fun syncJourneyNow() {
        val active = runCatching { activeNotifications }.getOrNull() ?: return
        JourneyMonitor.sync(this, active)
    }

    /** Re-reads the notification centre and forwards active items again. */
    fun captureActiveNow() {
        val active = runCatching { activeNotifications }.getOrNull() ?: return
        JourneyMonitor.sync(this, active)
        active.forEach { sbn ->
            if (sbn.packageName in CallMonitor.CALL_PACKAGES) {
                runCatching { CallMonitor.onNotification(sbn) }
            }
            if (!shouldCapture(sbn)) return@forEach
            runCatching { NotificationDumper.dump(this, sbn, fromActive = true) }
                .onSuccess {
                    LogStore.appendRecord(this, it)
                    BleLink.offerNotification(it)
                }
                .onFailure { LogStore.appendDumpError(this, sbn, it) }
        }
    }

    override fun onNotificationPosted(sbn: StatusBarNotification?) {
        if (sbn == null) return
        if (sbn.packageName in CallMonitor.CALL_PACKAGES) {
            runCatching { CallMonitor.onNotification(sbn) }
        }
        if (sbn.packageName in JourneyNotification.MAPS_PACKAGES) {
            JourneyMonitor.onPosted(this, sbn)
        }
        if (!shouldCapture(sbn)) return
        runCatching { NotificationDumper.dump(this, sbn, fromActive = false) }
            .onSuccess {
                LogStore.appendRecord(this, it)
                BleLink.offerNotification(it)
            }
            .onFailure { LogStore.appendDumpError(this, sbn, it) }
    }

    override fun onNotificationRemoved(sbn: StatusBarNotification?) {
        if (sbn == null) return
        if (sbn.packageName in CallMonitor.CALL_PACKAGES) {
            runCatching { CallMonitor.onNotificationRemoved(sbn) }
        }
        if (sbn.packageName in JourneyNotification.MAPS_PACKAGES) {
            JourneyMonitor.onRemoved(this, sbn)
        }
        if (!shouldCapture(sbn)) return
        LogStore.appendRemoval(this, sbn)
    }

    private fun shouldCapture(sbn: StatusBarNotification): Boolean {
        if (!LogStore.isRecording(this)) return false
        if (sbn.packageName == packageName) return false
        if (sbn.packageName in TARGET_PACKAGES) return true
        return sbn.packageName in CallMonitor.CALL_PACKAGES &&
            sbn.notification.category == Notification.CATEGORY_CALL
    }

    companion object {
        val TARGET_PACKAGES = JourneyNotification.MAPS_PACKAGES

        @Volatile
        private var instance: LoggerService? = null

        /** Dumps the current notification centre again in the current session. */
        fun captureActive() {
            instance?.captureActiveNow()
        }

        /** Cheap periodic reconciliation of the active Maps journey flag. */
        fun syncJourney() {
            instance?.syncJourneyNow()
        }

        fun requestRebind(context: Context) {
            runCatching {
                NotificationListenerService.requestRebind(
                    ComponentName(context, LoggerService::class.java)
                )
            }
        }
    }
}
