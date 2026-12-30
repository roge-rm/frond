package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Test

class HostSensorsTest {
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
