package com.yugdev.orbit.journey

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class JourneyNotificationTest {

    @Test
    fun ongoingMapsNavigationCountsAsJourney() {
        assertTrue(
            JourneyNotification.isNavigation(
                "com.google.android.apps.maps",
                "navigation",
                ongoing = true
            )
        )
    }

    @Test
    fun mapsLiteNavigationCountsToo() {
        assertTrue(
            JourneyNotification.isNavigation(
                "com.google.android.apps.mapslite",
                "navigation",
                ongoing = true
            )
        )
    }

    @Test
    fun transientOrNonNavigationMapsNotificationsAreIgnored() {
        assertFalse(
            JourneyNotification.isNavigation(
                "com.google.android.apps.maps",
                "navigation",
                ongoing = false
            )
        )
        assertFalse(
            JourneyNotification.isNavigation(
                "com.google.android.apps.maps",
                "promo",
                ongoing = true
            )
        )
        assertFalse(
            JourneyNotification.isNavigation(
                "com.google.android.apps.maps",
                null,
                ongoing = true
            )
        )
    }

    @Test
    fun otherPackagesAreIgnoredEvenWithNavigationCategory() {
        assertFalse(
            JourneyNotification.isNavigation(
                "com.example.other",
                "navigation",
                ongoing = true
            )
        )
    }
}
