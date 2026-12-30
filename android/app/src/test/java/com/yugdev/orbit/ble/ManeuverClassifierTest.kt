package com.yugdev.orbit.ble

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import java.util.Calendar

class ManeuverClassifierTest {

    @Test
    fun turnRightWithDistance() {
        val state = ManeuverClassifier.classify("2.8 km · Turn right")!!
        assertEquals(Maneuver.RIGHT, state.maneuver)
        assertEquals(2800, state.distanceMeters)
    }

    @Test
    fun slightRightWithMeters() {
        val state = ManeuverClassifier.classify("650 m · Slight right")!!
        assertEquals(Maneuver.SLIGHT_RIGHT, state.maneuver)
        assertEquals(650, state.distanceMeters)
    }

    @Test
    fun turnLeftOntoStreet() {
        val state = ManeuverClassifier.classify("140 m · Turn left onto Erumapetty Rd")!!
        assertEquals(Maneuver.LEFT, state.maneuver)
        assertEquals(140, state.distanceMeters)
        assertEquals("Erumapetty Rd", state.roadName)
    }

    @Test
    fun roadNameFromOnPhrasing() {
        val state = ManeuverClassifier.classify("80 m · Turn right on Karikath Lane")!!
        assertEquals(Maneuver.RIGHT, state.maneuver)
        assertEquals("Karikath Lane", state.roadName)
    }

    @Test
    fun roadNameFromStayOnAndRoundabout() {
        assertEquals(
            "Main St",
            ManeuverClassifier.classify("Turn right to stay on Main St")!!.roadName
        )
        assertEquals(
            "X",
            ManeuverClassifier.classify("At the roundabout, take the 2nd exit onto X")!!.roadName
        )
        assertEquals(
            "NH 66",
            ManeuverClassifier.classify("Merge onto NH 66")!!.roadName
        )
    }

    @Test
    fun roadNameBlankWhenAbsent() {
        assertEquals("", ManeuverClassifier.classify("2.8 km · Turn right")!!.roadName)
        assertEquals("", ManeuverClassifier.classify("Rerouting…")!!.roadName)
    }

    @Test
    fun destinationLabelIsNotAManeuver() {
        val state = ManeuverClassifier.classify("1.4 km · Thippilassery Center")!!
        assertEquals(Maneuver.DESTINATION, state.maneuver)
        assertEquals(1400, state.distanceMeters)
    }

    @Test
    fun headDirectionIsStraight() {
        val east = ManeuverClassifier.classify("Head east")!!
        assertEquals(Maneuver.STRAIGHT, east.maneuver)
        assertEquals(UNKNOWN_DISTANCE, east.distanceMeters)

        val south = ManeuverClassifier.classify("Head south on Aleeswaram Rd")!!
        assertEquals(Maneuver.STRAIGHT, south.maneuver)
    }

    @Test
    fun arrivingCarriesDestinationText() {
        val state = ManeuverClassifier.classify(
            title = "Arriving",
            subText = null,
            text = "at Thippilassery Center"
        )!!
        assertEquals(Maneuver.ARRIVE, state.maneuver)
        assertEquals(0, state.distanceMeters)
    }

    @Test
    fun reroutingAndStarting() {
        assertEquals(Maneuver.REROUTING, ManeuverClassifier.classify("Rerouting…")!!.maneuver)
        assertEquals(
            Maneuver.START_NAVIGATION,
            ManeuverClassifier.classify("Starting navigation…")!!.maneuver
        )
    }

    @Test
    fun turnRightToStayUsesTitleNotIcon() {
        val state = ManeuverClassifier.classify("Turn right to stay on Main St")!!
        assertEquals(Maneuver.RIGHT, state.maneuver)
    }

    @Test
    fun roundaboutExitNumber() {
        val second = ManeuverClassifier.classify(
            "At the roundabout, take the 2nd exit onto X"
        )!!
        assertEquals(Maneuver.ROUNDABOUT_2, second.maneuver)

        val third = ManeuverClassifier.classify("Take the 3rd exit")!!
        assertEquals(Maneuver.ROUNDABOUT_3, third.maneuver)
    }

    @Test
    fun roundaboutExitWord() {
        val second = ManeuverClassifier.classify(
            "At the roundabout, take the second exit"
        )!!
        assertEquals(Maneuver.ROUNDABOUT_2, second.maneuver)
    }

    @Test
    fun uTurn() {
        val state = ManeuverClassifier.classify("200 m · Make a U-turn")!!
        assertEquals(Maneuver.U_TURN, state.maneuver)
        assertEquals(200, state.distanceMeters)
    }

    @Test
    fun uTurnUsesMirroredIconSide() {
        val left = ManeuverClassifier.classify(
            "200 m · Make a U-turn",
            iconSide = "left"
        )!!
        val right = ManeuverClassifier.classify(
            "200 m · Make a U-turn",
            iconSide = "right"
        )!!
        assertEquals(Maneuver.U_TURN_LEFT, left.maneuver)
        assertEquals(Maneuver.U_TURN_RIGHT, right.maneuver)
        assertEquals(200, right.distanceMeters)
    }

    @Test
    fun iconSideDoesNotChangeOtherManeuvers() {
        val state = ManeuverClassifier.classify(
            "130 m · Turn right onto MG Road",
            iconSide = "left"
        )!!
        assertEquals(Maneuver.RIGHT, state.maneuver)
    }

    @Test
    fun forkAndMerge() {
        assertEquals(Maneuver.FORK_LEFT, ManeuverClassifier.classify("Keep left onto X")!!.maneuver)
        assertEquals(Maneuver.MERGE, ManeuverClassifier.classify("Merge onto NH 66")!!.maneuver)
    }

    @Test
    fun highwayExit() {
        assertEquals(Maneuver.HIGHWAY_EXIT, ManeuverClassifier.classify("Take exit 12")!!.maneuver)
        assertEquals(Maneuver.HIGHWAY_EXIT, ManeuverClassifier.classify("Take the exit")!!.maneuver)
        assertEquals(
            Maneuver.HIGHWAY_ENTRANCE,
            ManeuverClassifier.classify("Take the ramp onto NH 66")!!.maneuver
        )
    }

    @Test
    fun etaFromTwelveHourClock() {
        val now = localTime(2026, Calendar.DECEMBER, 6, 18, 10)
        val state = ManeuverClassifier.classify("650 m · Slight right", "Arrive 6:24 pm", null, now)!!
        assertEquals(14, state.etaMinutes)
    }

    @Test
    fun etaFromTwentyFourHourClock() {
        val now = localTime(2026, Calendar.DECEMBER, 6, 18, 10)
        val state = ManeuverClassifier.classify("650 m · Slight right", "Arrive 18:24", null, now)!!
        assertEquals(14, state.etaMinutes)
    }

    @Test
    fun blankTitleIsIgnored() {
        assertNull(ManeuverClassifier.classify("", null, null))
        assertNull(ManeuverClassifier.classify(null, null, null))
    }

    private fun localTime(year: Int, month: Int, day: Int, hour: Int, minute: Int): Long {
        val calendar = Calendar.getInstance()
        calendar.clear()
        calendar.set(year, month, day, hour, minute, 0)
        return calendar.timeInMillis
    }
}
