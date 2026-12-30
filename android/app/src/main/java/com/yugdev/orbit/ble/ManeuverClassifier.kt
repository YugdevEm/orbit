package com.yugdev.orbit.ble

import java.util.Calendar
import java.util.Locale

/**
 * Turns a Google Maps navigation notification into the compact state the
 * display needs. Classification uses the notification `title`; the icon is
 * only consulted for the one thing the title omits: which way a U-turn bends.
 * Maps reuses the straight-arrow glyph for both "Continue straight" and
 * "Turn right to stay on ...", so the icon must not drive the main maneuver.
 */
object ManeuverClassifier {

    private val distancePrefix = Regex(
        """^\s*(\d+(?:[.,]\d+)?)\s*(m|km|ft|mi)\b\s*[·•∙\-–—|:]?\s*(.*)$""",
        RegexOption.IGNORE_CASE
    )

    private val exitNumber = Regex(
        """(?:take\s+(?:the\s+)?)?(\d+)(?:st|nd|rd|th)?\s+exit""",
        RegexOption.IGNORE_CASE
    )

    private val exitWord = Regex(
        """(first|second|third|fourth|fifth|sixth)\s+exit""",
        RegexOption.IGNORE_CASE
    )

    private val clock = Regex("""(\d{1,2}):(\d{2})\s*(am|pm)?""", RegexOption.IGNORE_CASE)

    private val ontoRoad = Regex("""\s+onto\s+(.+)$""", RegexOption.IGNORE_CASE)

    private val onRoad = Regex("""\s+on\s+(.+)$""", RegexOption.IGNORE_CASE)

    fun classify(
        title: String?,
        subText: String? = null,
        text: String? = null,
        nowMillis: Long = System.currentTimeMillis(),
        /**
         * `"left"` or `"right"` when the notification's mirrored large icon
         * reveals the U-turn direction; null when it cannot be read.
         */
        iconSide: String? = null
    ): NavigationState? {
        val raw = title?.trim().orEmpty()
        if (raw.isEmpty()) return null

        var distance = UNKNOWN_DISTANCE
        var instruction = raw
        distancePrefix.find(raw)?.let { match ->
            distance = toMeters(match.groupValues[1], match.groupValues[2])
            val rest = match.groupValues[3].trim()
            if (rest.isNotEmpty()) instruction = rest
        }

        val lower = instruction.lowercase(Locale.ROOT)
        val maneuver = maneuverFor(lower, distance, iconSide)
        val eta = etaMinutes(subText, nowMillis)
        val finalDistance = if (maneuver == Maneuver.ARRIVE) 0 else distance

        return NavigationState(
            maneuver = maneuver,
            distanceMeters = finalDistance,
            etaMinutes = eta,
            navigating = maneuver != Maneuver.NONE,
            roadName = roadFor(instruction)
        )
    }

    /** Extracts the destination road from Maps instruction phrasing. */
    private fun roadFor(instruction: String): String {
        val match = ontoRoad.find(instruction) ?: onRoad.find(instruction) ?: return ""
        return match.groupValues[1]
            .trim()
            .trimEnd('.', ',', ';', '!')
            .replace(Regex("""\s+"""), " ")
    }

    private fun maneuverFor(lower: String, distance: Int, iconSide: String?): Maneuver {
        if (lower.startsWith("arriv") || lower.contains("you have arrived")) {
            return Maneuver.ARRIVE
        }
        if (lower.contains("rerout") || lower.contains("recalculat") || lower.contains("re-routing")) {
            return Maneuver.REROUTING
        }
        if (lower.contains("starting navigation") || lower.contains("start navigation")) {
            return Maneuver.START_NAVIGATION
        }
        if (lower.contains("off route") || lower.contains("off-route")) {
            return Maneuver.OFF_ROUTE
        }

        val roundabout = lower.contains("roundabout") ||
            lower.contains("traffic circle") ||
            lower.contains("rotary")
        if (roundabout) return roundaboutExit(lower)
        if (lower.contains("exit") && (exitNumber.containsMatchIn(lower) || exitWord.containsMatchIn(lower))) {
            return roundaboutExit(lower)
        }

        if (lower.contains("u-turn") || lower.contains("u turn") || lower.contains("uturn")) {
            return when (iconSide) {
                "left" -> Maneuver.U_TURN_LEFT
                "right" -> Maneuver.U_TURN_RIGHT
                else -> Maneuver.U_TURN
            }
        }
        if (lower.contains("slight left") || lower.contains("bear left")) return Maneuver.SLIGHT_LEFT
        if (lower.contains("slight right") || lower.contains("bear right")) return Maneuver.SLIGHT_RIGHT
        if (lower.contains("sharp left")) return Maneuver.SHARP_LEFT
        if (lower.contains("sharp right")) return Maneuver.SHARP_RIGHT
        if (lower.contains("fork left") || lower.contains("keep left")) return Maneuver.FORK_LEFT
        if (lower.contains("fork right") || lower.contains("keep right")) return Maneuver.FORK_RIGHT
        if (lower.contains("merge")) return Maneuver.MERGE
        if (lower.contains("ramp") || lower.contains("on-ramp") || lower.contains("highway entrance")) {
            return Maneuver.HIGHWAY_ENTRANCE
        }
        // Any remaining "exit" is a highway exit; roundabout exits were handled
        // above, so "Exit 12" and "Take the exit" land here.
        if (lower.contains("exit")) return Maneuver.HIGHWAY_EXIT

        if (lower.contains("turn left") || lower.contains("left turn") || lower.contains("left onto")) {
            return Maneuver.LEFT
        }
        if (lower.contains("turn right") || lower.contains("right turn") || lower.contains("right onto")) {
            return Maneuver.RIGHT
        }

        if (lower.startsWith("head ") ||
            lower.contains("continue straight") ||
            lower.contains("go straight") ||
            lower.contains("straight ahead") ||
            lower == "straight" ||
            lower.startsWith("continue ")
        ) {
            return Maneuver.STRAIGHT
        }

        return if (distance >= 0) Maneuver.DESTINATION else Maneuver.NONE
    }

    private fun roundaboutExit(lower: String): Maneuver {
        exitNumber.find(lower)?.let { match ->
            return when (match.groupValues[1].toIntOrNull()) {
                1 -> Maneuver.ROUNDABOUT_1
                2 -> Maneuver.ROUNDABOUT_2
                3 -> Maneuver.ROUNDABOUT_3
                else -> Maneuver.ROUNDABOUT_OTHER
            }
        }
        exitWord.find(lower)?.let { match ->
            return when (match.groupValues[1].lowercase(Locale.ROOT)) {
                "first" -> Maneuver.ROUNDABOUT_1
                "second" -> Maneuver.ROUNDABOUT_2
                "third" -> Maneuver.ROUNDABOUT_3
                else -> Maneuver.ROUNDABOUT_OTHER
            }
        }
        return Maneuver.ROUNDABOUT_OTHER
    }

    private fun toMeters(value: String, unit: String): Int {
        val number = value.replace(',', '.').toDoubleOrNull() ?: return UNKNOWN_DISTANCE
        val meters = when (unit.lowercase(Locale.ROOT)) {
            "m" -> number
            "km" -> number * 1000
            "ft" -> number * 0.3048
            "mi" -> number * 1609.344
            else -> return UNKNOWN_DISTANCE
        }
        return meters.toInt().coerceIn(0, 65534)
    }

    private fun etaMinutes(subText: String?, nowMillis: Long): Int {
        val raw = subText?.trim().orEmpty()
        if (raw.isEmpty()) return UNKNOWN_ETA
        val match = clock.find(raw) ?: return UNKNOWN_ETA
        var hour = match.groupValues[1].toIntOrNull() ?: return UNKNOWN_ETA
        val minute = match.groupValues[2].toIntOrNull() ?: return UNKNOWN_ETA
        val ampm = match.groupValues[3].lowercase(Locale.ROOT)
        if (minute !in 0..59) return UNKNOWN_ETA
        if (ampm == "pm" && hour in 1..11) hour += 12
        if (ampm == "am" && hour == 12) hour = 0
        if (hour !in 0..23) return UNKNOWN_ETA

        val calendar = Calendar.getInstance().apply { timeInMillis = nowMillis }
        val now = calendar.get(Calendar.HOUR_OF_DAY) * 60 + calendar.get(Calendar.MINUTE)
        var target = hour * 60 + minute
        if (target < now) target += 24 * 60
        return (target - now).coerceIn(0, 65534)
    }
}
