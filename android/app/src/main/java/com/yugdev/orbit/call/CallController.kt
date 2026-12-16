package com.yugdev.orbit.call

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.telecom.TelecomManager
import android.util.Log
import androidx.core.content.ContextCompat
import com.yugdev.orbit.capture.LogStore
import org.json.JSONObject

/**
 * Ends the phone's current call when the display's button asks for it.
 *
 * Android 9+ exposes TelecomManager.endCall() to apps holding the runtime
 * ANSWER_PHONE_CALLS permission; the display never needs the dialer role.
 */
object CallController {

    private const val TAG = "OrbitCall"

    fun hasDropPermission(context: Context): Boolean =
        ContextCompat.checkSelfPermission(context, Manifest.permission.ANSWER_PHONE_CALLS) ==
            PackageManager.PERMISSION_GRANTED

    @Suppress("MissingPermission", "DEPRECATION")
    fun dropCall(context: Context): Boolean {
        val app = context.applicationContext
        if (!hasDropPermission(app)) {
            Log.w(TAG, "dropCall: ANSWER_PHONE_CALLS not granted")
            audit(app, false, "permission")
            return false
        }
        val result = runCatching {
            val telecom = app.getSystemService(TelecomManager::class.java)
                ?: return@runCatching false
            telecom.endCall()
        }.onFailure {
            Log.w(TAG, "dropCall failed", it)
        }.getOrDefault(false)
        Log.i(TAG, "dropCall -> $result")
        audit(app, result, null)
        return result
    }

    private fun audit(context: Context, ok: Boolean, error: String?) {
        runCatching {
            val record = JSONObject()
                .put("type", "event")
                .put("event", "display_drop_call")
                .put("ok", ok)
            if (error != null) record.put("error", error)
            LogStore.appendDiagnostic(context, record)
        }
    }
}
