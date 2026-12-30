package com.rm.frond

internal object HostSensors {
    init { System.loadLibrary("frondcard") }

    private external fun supports(id: String, command: String): Boolean
    external fun temperatureArgument(value: String): String
    data class Sensor(val command: String, val title: String)

    private val sensors = listOf(
        Sensor("maemo-temperature", "Temperature (°C)"),
        Sensor("maemo-light", "Light (broadband and infrared counts)"),
        Sensor("maemo-acceleration", "Acceleration (X Y Z in milli-g)"),
        Sensor("maemo-proximity", "Proximity")
    )

    fun forDevice(id: String) = sensors.filter { supports(id, it.command) }
}
