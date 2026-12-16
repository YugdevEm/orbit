package com.yugdev.orbit.capture

import android.app.Notification
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.drawable.BitmapDrawable
import android.graphics.drawable.Drawable
import android.graphics.drawable.Icon
import android.os.Bundle
import android.os.PowerManager
import android.service.notification.StatusBarNotification
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.RemoteViews
import android.widget.TextView
import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale

/**
 * Turns a StatusBarNotification into a JSON record. Everything here is
 * best-effort: a notification is another app's data and any field can be
 * missing or unreadable.
 */
object NotificationDumper {

    fun dump(
        context: Context,
        sbn: StatusBarNotification,
        fromActive: Boolean
    ): JSONObject {
        val n = sbn.notification
        val o = JSONObject()

        o.put("type", "notification")
        o.put("fromActive", fromActive)
        o.put("pkg", sbn.packageName)
        o.put("appLabel", appLabel(context, sbn.packageName))
        o.put("id", sbn.id)
        o.put("tag", sbn.tag ?: JSONObject.NULL)
        o.put("key", sbn.key)
        o.put("postTime", sbn.postTime)
        o.put("when", n.`when`)
        o.put("ongoing", sbn.isOngoing)
        o.put("clearable", sbn.isClearable)
        o.put("category", n.category ?: JSONObject.NULL)
        o.put("channel", n.channelId ?: JSONObject.NULL)
        o.put("group", n.group ?: JSONObject.NULL)
        o.put("sortKey", n.sortKey ?: JSONObject.NULL)
        o.put("number", n.number)
        o.put("locale", Locale.getDefault().toLanguageTag())
        o.put("screenOn", isScreenOn(context))

        val extras = n.extras
        o.put("title", str(extras.getCharSequence(Notification.EXTRA_TITLE)))
        o.put("titleBig", str(extras.getCharSequence(Notification.EXTRA_TITLE_BIG)))
        o.put("text", str(extras.getCharSequence(Notification.EXTRA_TEXT)))
        o.put("bigText", str(extras.getCharSequence(Notification.EXTRA_BIG_TEXT)))
        o.put("subText", str(extras.getCharSequence(Notification.EXTRA_SUB_TEXT)))
        o.put("infoText", str(extras.getCharSequence(Notification.EXTRA_INFO_TEXT)))
        o.put("summaryText", str(extras.getCharSequence(Notification.EXTRA_SUMMARY_TEXT)))
        o.put(
            "conversationTitle",
            str(extras.getCharSequence(Notification.EXTRA_CONVERSATION_TITLE))
        )
        o.put("ticker", str(n.tickerText))
        o.put("template", extras.getString(Notification.EXTRA_TEMPLATE) ?: JSONObject.NULL)

        val progress = extras.getInt(Notification.EXTRA_PROGRESS, -1)
        if (progress >= 0) {
            o.put("progress", progress)
            o.put("progressMax", extras.getInt(Notification.EXTRA_PROGRESS_MAX, 0))
            o.put(
                "progressIndeterminate",
                extras.getBoolean(Notification.EXTRA_PROGRESS_INDETERMINATE, false)
            )
        }

        o.put("extras", dumpExtras(extras))
        o.put("actions", dumpActions(context, n, sbn.packageName))
        o.put("smallIcon", dumpIcon(context, n.getSmallIcon(), "small"))
        o.put("largeIcon", dumpIcon(context, n.getLargeIcon(), "large"))
        o.put("remoteViews", dumpRemoteViews(context, n, sbn.packageName))

        return o
    }

    private fun str(value: CharSequence?): Any =
        if (value == null) JSONObject.NULL else value.toString().take(4000)

    private fun dumpExtras(extras: Bundle): JSONObject {
        val o = JSONObject()
        for (key in extras.keySet()) {
            val value = runCatching { extras.get(key) }
                .getOrElse { "<error ${it.javaClass.simpleName}>" }
            o.put(key, safeValue(value))
        }
        return o
    }

    private fun safeValue(value: Any?): Any = when (value) {
        null -> JSONObject.NULL
        is CharSequence -> value.toString().take(4000)
        is Boolean, is Int, is Long -> value
        is Float -> if (value.isFinite()) value else value.toString()
        is Double -> if (value.isFinite()) value else value.toString()
        is Bitmap -> "<Bitmap ${value.width}x${value.height}>"
        is Bundle -> "<Bundle keys=${value.keySet().size}>"
        is Array<*> -> value.map { it?.javaClass?.simpleName ?: "null" }
        is Iterable<*> -> value.map { it?.javaClass?.simpleName ?: "null" }
        is android.app.PendingIntent -> "<PendingIntent>"
        is Icon -> iconSummary(value)
        else -> "<${value.javaClass.simpleName}>"
    }

    private fun iconSummary(icon: Icon): String = buildString {
        append("<Icon type=").append(icon.type)
        if (icon.type == Icon.TYPE_RESOURCE) {
            append(" pkg=").append(icon.resPackage)
            append(" res=").append(icon.resId)
        }
        append(">")
    }

    private fun dumpActions(
        context: Context,
        n: Notification,
        pkg: String
    ): JSONArray {
        val arr = JSONArray()
        n.actions?.forEach { action ->
            val o = JSONObject()
            o.put("title", action.title?.toString() ?: JSONObject.NULL)
            if (action.icon != 0) {
                runCatching {
                    val res = context.packageManager.getResourcesForApplication(pkg)
                    o.put("icon", res.getResourceEntryName(action.icon))
                }.onFailure {
                    o.put("iconRes", action.icon)
                }
            }
            o.put("hasRemoteInput", action.remoteInputs?.isNotEmpty() == true)
            arr.put(o)
        }
        return arr
    }

    private fun dumpIcon(context: Context, icon: Icon?, source: String): Any {
        if (icon == null) return JSONObject.NULL
        val o = JSONObject()
        o.put(
            "kind",
            when (icon.type) {
                Icon.TYPE_BITMAP -> "bitmap"
                Icon.TYPE_RESOURCE -> "resource"
                Icon.TYPE_URI -> "uri"
                else -> "unknown"
            }
        )
        if (icon.type == Icon.TYPE_RESOURCE) {
            o.put("pkg", icon.resPackage ?: JSONObject.NULL)
            o.put("resId", icon.resId)
            val resPkg = icon.resPackage
            if (resPkg != null) {
                runCatching {
                    val res = context.packageManager.getResourcesForApplication(resPkg)
                    o.put("name", res.getResourceEntryName(icon.resId))
                }
            }
        }
        runCatching {
            val drawable = icon.loadDrawable(context)
            if (drawable != null) {
                val bitmap = drawableToBitmap(drawable, 128)
                val info = IconStore.save(context, bitmap, source)
                o.put("w", info.width)
                o.put("h", info.height)
                o.put("sha256", info.sha256)
                o.put("hash", info.dhash)
                o.put("file", info.fileName)
                if (source == "large") {
                    // Maps mirrors this glyph for left/right U-turns; keep the
                    // reading in the log so a doubtful case can be audited.
                    o.put("side", ManeuverIcon.side(bitmap) ?: JSONObject.NULL)
                }
            }
        }.onFailure {
            o.put("error", it.javaClass.simpleName)
        }
        return o
    }

    private fun dumpRemoteViews(
        context: Context,
        n: Notification,
        pkg: String
    ): Any {
        val views = mutableListOf<Pair<String, RemoteViews>>()
        runCatching { n.contentView?.let { views.add("content" to it) } }
        runCatching { n.bigContentView?.let { views.add("big" to it) } }
        runCatching { n.headsUpContentView?.let { views.add("headsUp" to it) } }
        if (views.isEmpty()) return JSONObject.NULL

        val o = JSONObject()
        val pkgContext = runCatching {
            context.createPackageContext(pkg, 0)
        }.getOrDefault(context)

        for ((name, remoteViews) in views) {
            val entry = JSONObject()
            entry.put("layoutId", remoteViews.layoutId)
            runCatching {
                val host = FrameLayout(pkgContext)
                val view = remoteViews.apply(pkgContext, host)
                val texts = mutableListOf<String>()
                collectTexts(view, texts)
                entry.put("text", JSONArray(texts.take(30)))
            }.onFailure {
                entry.put("error", it.javaClass.simpleName)
            }
            o.put(name, entry)
        }
        return o
    }

    private fun collectTexts(view: View, out: MutableList<String>) {
        if (view is TextView) {
            val text = view.text?.toString()?.trim()
            if (!text.isNullOrEmpty()) out.add(text.take(500))
        }
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) {
                collectTexts(view.getChildAt(i), out)
            }
        }
    }

    private fun drawableToBitmap(drawable: Drawable, maxSize: Int): Bitmap {
        if (drawable is BitmapDrawable && drawable.bitmap != null) {
            val src = drawable.bitmap
            return if (src.width <= maxSize && src.height <= maxSize) {
                src
            } else {
                scaleToFit(src, maxSize)
            }
        }
        val width = drawable.intrinsicWidth.coerceAtLeast(1)
        val height = drawable.intrinsicHeight.coerceAtLeast(1)
        val scale = minOf(
            maxSize.toFloat() / width,
            maxSize.toFloat() / height,
            1f
        )
        val outWidth = (width * scale).toInt().coerceAtLeast(1)
        val outHeight = (height * scale).toInt().coerceAtLeast(1)
        val bitmap = Bitmap.createBitmap(outWidth, outHeight, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(bitmap)
        drawable.setBounds(0, 0, outWidth, outHeight)
        drawable.draw(canvas)
        return bitmap
    }

    private fun scaleToFit(src: Bitmap, maxSize: Int): Bitmap {
        val scale = minOf(
            maxSize.toFloat() / src.width,
            maxSize.toFloat() / src.height
        )
        val width = (src.width * scale).toInt().coerceAtLeast(1)
        val height = (src.height * scale).toInt().coerceAtLeast(1)
        return Bitmap.createScaledBitmap(src, width, height, true)
    }

    private fun isScreenOn(context: Context): Boolean {
        val pm = context.getSystemService(Context.POWER_SERVICE) as? PowerManager
            ?: return false
        return pm.isInteractive
    }

    private fun appLabel(context: Context, pkg: String): Any = runCatching {
        val pm = context.packageManager
        pm.getApplicationLabel(pm.getApplicationInfo(pkg, 0)).toString()
    }.getOrDefault(JSONObject.NULL)
}
