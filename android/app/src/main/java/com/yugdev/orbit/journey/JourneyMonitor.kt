package com.yugdev.orbit.journey

import android.content.Context
import android.service.notification.StatusBarNotification
import android.util.Log
import com.yugdev.orbit.ble.BleLink
import com.yugdev.orbit.capture.LogStore

/**
 * Tracks whether an ongoing Google Maps navigation notification exists.
 * NotificationListenerService forwards every posted/removed notification and
 * syncs the active list when it connects; the BLE display gets the resulting
 * journey flag explicitly instead of inferring cancellation from silence.
 */
object JourneyMonitor {

    private const val TAG = "OrbitJourney"
    private val lock = Any()
    private val activeKeys = mutableSetOf<String>()

    @Volatile
    var isActive: Boolean = false
        private set

    fun sync(context: Context, notifications: Array<StatusBarNotification>?) {
        if (notifications == null) return
        val next = notifications
            .filter { isNavigation(it) }
            .map { it.key }
            .toSet()
        val changed: Boolean
        var count: Int
        synchronized(lock) {
            val before = isActive
            activeKeys.clear()
            activeKeys.addAll(next)
            isActive = activeKeys.isNotEmpty()
            changed = before != isActive
            count = activeKeys.size
        }
        if (changed) publish(context, "sync", count)
    }

    fun onPosted(context: Context, sbn: StatusBarNotification) {
        val navigation = isNavigation(sbn)
        val changed: Boolean
        var count: Int
        synchronized(lock) {
            val before = isActive
            if (navigation) {
                activeKeys.add(sbn.key)
            } else {
                activeKeys.remove(sbn.key)
            }
            isActive = activeKeys.isNotEmpty()
            changed = before != isActive
            count = activeKeys.size
        }
        if (changed) publish(context, "posted", count)
    }

    fun onRemoved(context: Context, sbn: StatusBarNotification) {
        val changed: Boolean
        var count: Int
        synchronized(lock) {
            val before = isActive
            activeKeys.remove(sbn.key)
            isActive = activeKeys.isNotEmpty()
            changed = before != isActive
            count = activeKeys.size
        }
        if (changed) publish(context, "removed", count)
    }

    private fun isNavigation(sbn: StatusBarNotification): Boolean =
        JourneyNotification.isNavigation(
            sbn.packageName,
            sbn.notification.category,
            sbn.isOngoing
        )

    private fun publish(context: Context, reason: String, keys: Int) {
        val active = isActive
        Log.i(TAG, "journey active=$active ($reason, keys=$keys)")
        LogStore.appendEvent(context, if (active) "journey_active" else "journey_inactive")
        BleLink.offerAppState(LogStore.isRecording(context), active)
        if (!active) BleLink.sendIdle()
    }
}
