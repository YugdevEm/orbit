package com.yugdev.orbit

import android.content.ComponentName
import android.content.Context
import android.service.notification.NotificationListenerService
import android.service.notification.StatusBarNotification
import com.yugdev.orbit.ble.BleLink
import com.yugdev.orbit.capture.LogStore
import com.yugdev.orbit.capture.NotificationDumper

/**
 * The system binds this once the user grants notification access. It is the
 * only source of navigation data for the whole project, so it deliberately
 * does very little: filter, dump, queue.
 */
class LoggerService : NotificationListenerService() {

    override fun onListenerConnected() {
        super.onListenerConnected()
        LogStore.resumeSession(this)
        LogStore.appendEvent(this, "listener_connected")
        if (!LogStore.isRecording(this)) return
        val active = runCatching { activeNotifications }.getOrNull() ?: return
        active.forEach { sbn ->
            if (shouldCapture(sbn)) {
                runCatching { NotificationDumper.dump(this, sbn, fromActive = true) }
                    .onSuccess {
                        LogStore.appendRecord(this, it)
                        BleLink.offerNotification(it)
                    }
                    .onFailure { LogStore.appendDumpError(this, sbn, it) }
            }
        }
    }

    override fun onListenerDisconnected() {
        LogStore.appendEvent(this, "listener_disconnected")
        super.onListenerDisconnected()
    }

    override fun onNotificationPosted(sbn: StatusBarNotification?) {
        if (sbn == null || !shouldCapture(sbn)) return
        runCatching { NotificationDumper.dump(this, sbn, fromActive = false) }
            .onSuccess {
                LogStore.appendRecord(this, it)
                BleLink.offerNotification(it)
            }
            .onFailure { LogStore.appendDumpError(this, sbn, it) }
    }

    override fun onNotificationRemoved(sbn: StatusBarNotification?) {
        if (sbn == null || !shouldCapture(sbn)) return
        LogStore.appendRemoval(this, sbn)
    }

    private fun shouldCapture(sbn: StatusBarNotification): Boolean {
        if (!LogStore.isRecording(this)) return false
        if (sbn.packageName == packageName) return false
        return sbn.packageName in TARGET_PACKAGES
    }

    companion object {
        val TARGET_PACKAGES = setOf(
            "com.google.android.apps.maps",
            "com.google.android.apps.mapslite"
        )

        fun requestRebind(context: Context) {
            runCatching {
                NotificationListenerService.requestRebind(
                    ComponentName(context, LoggerService::class.java)
                )
            }
        }
    }
}
