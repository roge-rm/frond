package com.rm.frond

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.content.pm.PackageManager
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Bundle
import android.os.Looper
import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

internal class SpringboardLocation(
    private val context: Context,
    private val scope: CoroutineScope,
    private val link: ControlLink,
    private val commandName: String = "springboard-location",
) : LocationListener {
    enum class Source { OFF, MANUAL, HOST }

    var source by mutableStateOf<Source?>(null)
        private set
    var latitude by mutableStateOf("")
        private set
    var longitude by mutableStateOf("")
        private set
    var status by mutableStateOf<String?>(null)
        private set
    var changing by mutableStateOf(false)
        private set

    private val manager = context.getSystemService(LocationManager::class.java)
    val hostSupported get() = manager?.allProviders?.contains(LocationManager.GPS_PROVIDER) == true
    val hasPermission get() = ContextCompat.checkSelfPermission(context, Manifest.permission.ACCESS_FINE_LOCATION) ==
        PackageManager.PERMISSION_GRANTED

    private val commands = Mutex()
    private var foreground = false
    private var listening = false
    private var providerEnabled = false
    private var update: Job? = null
    private var expires: Job? = null

    fun setForeground(value: Boolean) {
        foreground = value
        if (value) refresh() else stopListening()
    }

    fun refresh() {
        scope.launch {
            commands.withLock {
                val reply = command()
                source = if (reply.ok) when (reply.code) {
                    "off" -> Source.OFF
                    "manual" -> Source.MANUAL
                    "host" -> Source.HOST
                    else -> null
                } else null
                val position = reply.message.substringAfter(' ').split(',')
                if (source != null && position.size == 2) {
                    latitude = position[0]
                    longitude = position[1]
                }
                updateListening()
            }
        }
    }

    fun useManual(latitude: Double, longitude: Double) {
        select(Source.MANUAL, "manual $latitude,$longitude") {
            this.latitude = latitude.toString()
            this.longitude = longitude.toString()
        }
    }

    fun turnOff() = select(Source.OFF, "off") { }

    fun useHost() {
        if (!hasPermission) {
            status = "Precise location permission is needed"
            return
        }
        select(Source.HOST, "host") { }
    }

    private fun select(selected: Source, argument: String, applied: () -> Unit) {
        if (changing) return
        changing = true
        scope.launch {
            try {
                commands.withLock {
                    val reply = command(argument)
                    if (!reply.ok) {
                        status = reply.message
                        return@withLock
                    }
                    source = selected
                    applied()
                    status = null
                    updateListening()
                }
            } finally {
                changing = false
            }
        }
    }

    @SuppressLint("MissingPermission")
    private fun updateListening() {
        val gps = manager
        if (!foreground || source != Source.HOST || gps == null || !hostSupported || !hasPermission) {
            stopListening()
            status = if (source == Source.HOST && foreground) {
                if (hostSupported) "Precise location permission is needed" else "Phone location unavailable"
            } else null
            return
        }
        if (listening) return
        try {
            gps.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1_000L, 0f, this, Looper.getMainLooper())
            listening = true
            providerEnabled = gps.isProviderEnabled(LocationManager.GPS_PROVIDER)
            status = if (providerEnabled) "Waiting for phone location" else "Phone location is off"
        } catch (_: SecurityException) {
            status = "Precise location permission is needed"
        } catch (_: IllegalArgumentException) {
            status = "Phone location unavailable"
        }
    }

    private fun stopListening() {
        if (!listening) return
        listening = false
        providerEnabled = false
        manager?.removeUpdates(this)
        clearFix()
    }

    private fun clearFix() {
        expires?.cancel()
        scope.launch {
            commands.withLock { if (source == Source.HOST) command("unavailable") }
        }
    }

    override fun onLocationChanged(location: Location) {
        if (!listening || !providerEnabled || source != Source.HOST || update?.isActive == true) return
        if (location.latitude !in -90.0..90.0 || location.longitude !in -180.0..180.0) return
        if (SystemClock.elapsedRealtimeNanos() - location.elapsedRealtimeNanos > 15_000_000_000L) return
        update = scope.launch {
            commands.withLock {
                if (!listening || !providerEnabled || source != Source.HOST) return@withLock
                val reply = command("fix ${location.latitude},${location.longitude}")
                if (reply.ok && listening && providerEnabled) {
                    status = "Using phone location"
                    expires?.cancel()
                    expires = scope.launch {
                        delay(15_000L)
                        status = "Waiting for phone location"
                        clearFix()
                    }
                }
            }
        }
    }

    override fun onProviderEnabled(provider: String) {
        if (!listening) return
        providerEnabled = true
        status = "Waiting for phone location"
    }

    override fun onProviderDisabled(provider: String) {
        if (!listening) return
        providerEnabled = false
        status = "Phone location is off"
        clearFix()
    }

    @Suppress("OVERRIDE_DEPRECATION")
    override fun onStatusChanged(provider: String?, status: Int, extras: Bundle?) = Unit

    private suspend fun command(argument: String = "") = withContext(Dispatchers.IO) {
        link.request(commandName, argument, timeoutSeconds = 5)
    }
}
