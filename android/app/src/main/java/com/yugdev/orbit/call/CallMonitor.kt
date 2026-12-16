package com.yugdev.orbit.call

import android.Manifest
import android.app.Notification
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.service.notification.StatusBarNotification
import android.telephony.PhoneStateListener
import android.telephony.TelephonyCallback
import android.telephony.TelephonyManager
import android.util.Log
import androidx.core.content.ContextCompat
import com.yugdev.orbit.ble.BleLink
import com.yugdev.orbit.ble.OrbitProtocol
import java.util.Locale

/**
 * Tracks the phone's real call state and forwards it to the display.
 *
 * Telephony call state is the source of truth for ringing/active/ended. The
 * dialer notification is only consulted for the caller label, because InCallUI
 * hides its notification while its own call screen is in front but the call is
 * still active.
 */
object CallMonitor {

    private const val TAG = "OrbitCall"
    private val main = Handler(Looper.getMainLooper())

    private var telephony: TelephonyManager? = null
    private var callback: Any? = null
    private var started = false
    private var state = TelephonyManager.CALL_STATE_IDLE
    private var label = ""
    private var pendingLabel = ""
    private var fallbackActive = false

    // OxygenOS/AOSP InCallUI and common dialer packages.
    val CALL_PACKAGES = setOf(
        "com.android.incallui",
        "com.android.phone",
        "com.android.contacts",
        "com.android.dialer",
        "com.google.android.dialer",
        "com.android.server.telecom",
        "com.oplus.aicall"
    )

    fun hasPermission(context: Context): Boolean =
        ContextCompat.checkSelfPermission(context, Manifest.permission.READ_PHONE_STATE) ==
            PackageManager.PERMISSION_GRANTED

    fun start(context: Context) {
        val app = context.applicationContext
        main.post {
            if (!hasPermission(app)) {
                Log.i(TAG, "READ_PHONE_STATE missing; notification fallback active")
                return@post
            }
            val manager = app.getSystemService(TelephonyManager::class.java) ?: return@post
            if (started && telephony === manager) return@post
            stopInternal()
            telephony = manager
            started = true

            if (Build.VERSION.SDK_INT >= 31) {
                val cb = object : TelephonyCallback(), TelephonyCallback.CallStateListener {
                    override fun onCallStateChanged(callState: Int) {
                        handleState(callState)
                    }
                }
                runCatching { manager.registerTelephonyCallback(app.mainExecutor, cb) }
                    .onFailure { Log.w(TAG, "registerTelephonyCallback failed", it) }
                callback = cb
            } else {
                @Suppress("DEPRECATION")
                val listener = object : PhoneStateListener() {
                    @Deprecated("Deprecated in Java")
                    override fun onCallStateChanged(callState: Int, phoneNumber: String?) {
                        handleState(callState)
                    }
                }
                @Suppress("DEPRECATION")
                runCatching { manager.listen(listener, PhoneStateListener.LISTEN_CALL_STATE) }
                    .onFailure { Log.w(TAG, "PhoneStateListener failed", it) }
                callback = listener
            }

            val initial = runCatching { manager.callState }
                .getOrDefault(TelephonyManager.CALL_STATE_IDLE)
            state = initial
            Log.i(TAG, "telephony listener started state=$initial")
            if (initial != TelephonyManager.CALL_STATE_IDLE) {
                if (pendingLabel.isNotEmpty()) label = pendingLabel
                BleLink.offerCall(if (initial == TelephonyManager.CALL_STATE_RINGING) {
                    OrbitProtocol.CALL_RINGING
                } else {
                    OrbitProtocol.CALL_ACTIVE
                }, label)
            }
        }
    }

    fun stop() {
        main.post {
            stopInternal()
        }
    }

    private fun stopInternal() {
        val manager = telephony
        val cb = callback
        if (manager != null && cb != null) {
            if (Build.VERSION.SDK_INT >= 31 && cb is TelephonyCallback) {
                runCatching { manager.unregisterTelephonyCallback(cb) }
            } else if (cb is PhoneStateListener) {
                @Suppress("DEPRECATION")
                runCatching { manager.listen(cb, PhoneStateListener.LISTEN_NONE) }
            }
        }
        telephony = null
        callback = null
        started = false
        state = TelephonyManager.CALL_STATE_IDLE
        label = ""
        pendingLabel = ""
        fallbackActive = false
    }

    /** Called from LoggerService for notifications posted by a dialer package. */
    fun onNotification(sbn: StatusBarNotification) {
        if (sbn.packageName !in CALL_PACKAGES) return
        val n = sbn.notification
        if (n.category != Notification.CATEGORY_CALL) return
        // Incoming/ongoing call notifications are ongoing or carry a
        // full-screen intent; missed-call notifications are neither.
        if (!sbn.isOngoing && n.fullScreenIntent == null) return

        val extras = n.extras
        val title = extras.getCharSequence(Notification.EXTRA_TITLE)?.toString()
        val text = extras.getCharSequence(Notification.EXTRA_TEXT)?.toString()
        val next = CallNotification.pickLabel(title, text) ?: return

        Log.i(TAG, "call notification labelLen=${next.length} state=$state started=$started")
        main.post {
            pendingLabel = next
            if (!started) {
                // READ_PHONE_STATE not granted: show the notification-derived
                // caller, treating a repeated post as the answered state.
                val type = if (fallbackActive) {
                    OrbitProtocol.CALL_ACTIVE
                } else {
                    OrbitProtocol.CALL_RINGING
                }
                fallbackActive = true
                if (next != label || type == OrbitProtocol.CALL_ACTIVE) {
                    label = next
                    BleLink.offerCall(type, label)
                }
                return@post
            }
            if (state == TelephonyManager.CALL_STATE_IDLE) return@post
            if (next == label) return@post
            label = next
            BleLink.offerCall(wireType(state), label)
        }
    }

    /** Called when a dialer call notification disappears. Telephony, when
     * available, is authoritative for the end transition. */
    fun onNotificationRemoved(sbn: StatusBarNotification) {
        if (sbn.packageName !in CALL_PACKAGES) return
        val n = sbn.notification
        if (n.category != Notification.CATEGORY_CALL) return
        main.post {
            if (started || !fallbackActive) return@post
            fallbackActive = false
            label = ""
            pendingLabel = ""
            BleLink.offerCall(OrbitProtocol.CALL_ENDED, "")
        }
    }

    private fun handleState(newState: Int) {
        if (!started) return
        val previous = state
        state = newState
        Log.i(TAG, "call state $previous -> $newState labelLen=${pendingLabel.length}")

        if (newState == TelephonyManager.CALL_STATE_IDLE) {
            if (previous != TelephonyManager.CALL_STATE_IDLE) {
                label = ""
                pendingLabel = ""
                fallbackActive = false
                BleLink.offerCall(OrbitProtocol.CALL_ENDED, "")
            }
            return
        }

        // A notification may have arrived just before the telephony callback.
        if (label != pendingLabel || previous != newState) {
            label = pendingLabel
            BleLink.offerCall(wireType(newState), label)
        }
    }

    private fun wireType(callState: Int): Int = when (callState) {
        TelephonyManager.CALL_STATE_RINGING -> OrbitProtocol.CALL_RINGING
        TelephonyManager.CALL_STATE_OFFHOOK -> OrbitProtocol.CALL_ACTIVE
        else -> OrbitProtocol.CALL_ENDED
    }
}

/** Pure label selection, kept free of Android framework types for unit tests. */
object CallNotification {
    private val generic = setOf(
        "incoming call",
        "in call",
        "ongoing call",
        "current call",
        "calling",
        "ringing",
        "dialing"
    )

    fun pickLabel(title: String?, text: String?): String? {
        val t = title?.trim().orEmpty()
        val x = text?.trim().orEmpty()
        if (t.isNotEmpty() && t.lowercase(Locale.ROOT) !in generic) return t
        if (x.isNotEmpty() && x.lowercase(Locale.ROOT) !in generic) return x
        return t.takeIf { it.isNotEmpty() } ?: x.takeIf { it.isNotEmpty() }
    }
}
