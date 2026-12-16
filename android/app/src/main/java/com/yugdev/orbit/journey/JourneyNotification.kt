package com.yugdev.orbit.journey

/**
 * Pure classifier for the ongoing Google Maps navigation notification.
 * Kept free of framework types so the rule can be unit-tested on the JVM.
 */
object JourneyNotification {

    val MAPS_PACKAGES = setOf(
        "com.google.android.apps.maps",
        "com.google.android.apps.mapslite"
    )

    const val CATEGORY_NAVIGATION = "navigation"

    fun isNavigation(packageName: String, category: String?, ongoing: Boolean): Boolean =
        packageName in MAPS_PACKAGES &&
            category == CATEGORY_NAVIGATION &&
            ongoing
}
