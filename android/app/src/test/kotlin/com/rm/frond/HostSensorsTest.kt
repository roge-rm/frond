package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Test

class HostSensorsTest {
    @Test fun temperatureInDegrees() {
        for (value in listOf("21.5", "21,5")) assertEquals("21500", HostSensors.temperatureArgument(value))
        assertEquals("-55000", HostSensors.temperatureArgument("-55"))
        assertEquals("125000", HostSensors.temperatureArgument("125"))
        assertEquals("-125", HostSensors.temperatureArgument("-0.125"))
        for (value in listOf("", "x", "NaN", "21,5.2", "1 2", "125.001", "-55.1"))
            assertEquals("", HostSensors.temperatureArgument(value))
    }

    @Test fun readingsByMachine() {
        for (id in Device.entries.map { it.id } + "unknown") {
            val expected = when (id) {
                "nokia-n800" -> listOf("maemo-temperature")
                "nokia-n810" -> listOf("maemo-temperature", "maemo-light")
                "nokia-n900" -> listOf("maemo-light", "maemo-acceleration", "maemo-proximity")
                else -> emptyList()
            }
            assertEquals(id, expected, HostSensors.forDevice(id).map { it.command })
        }
    }
}
