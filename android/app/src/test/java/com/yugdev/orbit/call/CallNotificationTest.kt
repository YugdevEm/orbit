package com.yugdev.orbit.call

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class CallNotificationTest {

    @Test
    fun usesContactTitleWhenPresent() {
        assertEquals("Asha Rao", CallNotification.pickLabel("Asha Rao", "Mobile"))
    }

    @Test
    fun skipsGenericTitleForNumber() {
        assertEquals("+91 98765 43210", CallNotification.pickLabel("Incoming call", "+91 98765 43210"))
    }

    @Test
    fun genericTitleIsKeptWhenNothingBetterExists() {
        assertEquals("Incoming call", CallNotification.pickLabel("Incoming call", "  "))
        assertEquals("Incoming call", CallNotification.pickLabel("Incoming call", null))
    }

    @Test
    fun missingBothIsNull() {
        assertNull(CallNotification.pickLabel(null, " "))
        assertNull(CallNotification.pickLabel(" ", null))
    }
}
