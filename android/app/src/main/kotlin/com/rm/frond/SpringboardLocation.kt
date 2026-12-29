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

internal object LocationSource {
    init { System.loadLibrary("frondcard") }

    enum class Receiver { Springboard, BuiltIn, Serial }
    private external fun command(receiver: Int): String
    fun command(receiver: Receiver) = command(receiver.ordinal)

    external fun remaining(latitude: Double, longitude: Double, sampleMs: Long, nowMs: Long): Long
    external fun listen(host: Boolean, foreground: Boolean, permitted: Boolean): Boolean
    external fun argument(host: Boolean, position: String): String?
}

// A failed query leaves the guest's last selection in effect.
internal class HostFix {
    var pending = false
        private set

    fun selected(source: SpringboardLocation.Source?) {
        if (source != null) pending = source == SpringboardLocation.Source.HOST
    }

    fun cleared(ok: Boolean) {
        if (ok) pending = false
    }
}

internal class SpringboardLocation(
    private val context: Context,
    private val scope: CoroutineScope,
    private val link: ControlLink,
    receiver: LocationSource.Receiver = LocationSource.Receiver.Springboard,
) {
    private val commandName = LocationSource.command(receiver)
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
    private val hostFix = HostFix()
    private var listener: LocationListener? = null
    private val listening get() = listener != null
    private var providerEnabled = false
    private var generation = 0L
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
        val argument = LocationSource.argument(false, "$latitude,$longitude") ?: return
        select(Source.MANUAL, argument) {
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
                        status = "Location unavailable"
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
        hostFix.selected(source)
        val gps = manager
        if (gps == null || !LocationSource.listen(source == Source.HOST, foreground, hostSupported && hasPermission)) {
            stopListening()
            status = if (source == Source.HOST && foreground) {
                if (hostSupported) "Precise location permission is needed" else "Phone location unavailable"
            } else null
            return
        }
        if (listening) return
        clearFix()
        val subscription = object : LocationListener {
            override fun onLocationChanged(location: Location) {
                if (listener === this) received(location)
            }

            override fun onProviderEnabled(provider: String) {
                if (listener !== this) return
                providerEnabled = true
                status = "Waiting for phone location"
            }

            override fun onProviderDisabled(provider: String) {
                if (listener !== this) return
                providerEnabled = false
                status = "Phone location is off"
                clearFix()
            }

            @Suppress("OVERRIDE_DEPRECATION")
            override fun onStatusChanged(provider: String?, status: Int, extras: Bundle?) = Unit
        }
        try {
            providerEnabled = gps.isProviderEnabled(LocationManager.GPS_PROVIDER)
            gps.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1_000L, 0f, subscription, Looper.getMainLooper())
            listener = subscription
            status = if (providerEnabled) "Waiting for phone location" else "Phone location is off"
        } catch (_: SecurityException) {
            status = "Precise location permission is needed"
        } catch (_: IllegalArgumentException) {
            status = "Phone location unavailable"
        }
    }

    private fun stopListening() {
        clearFix()
        val subscription = listener ?: return
        listener = null
        providerEnabled = false
        try {
            manager?.removeUpdates(subscription)
        } catch (_: SecurityException) {
            // Permission was withdrawn while the provider was active.
        }
    }

    private fun clearFix() {
        val cleared = ++generation
        expires?.cancel()
        scope.launch {
            while (true) {
                commands.withLock {
                    if (generation != cleared || !hostFix.pending) return@launch
                    val reply = command("unavailable")
                    hostFix.cleared(reply.ok)
                    if (reply.code != "timeout" || !hostFix.pending) return@launch
                }
                delay(1_000L)
            }
        }
    }

    private fun received(location: Location) {
        if (!listening || !providerEnabled || source != Source.HOST) return
        val sampleMs = location.elapsedRealtimeNanos / 1_000_000L
        fun remaining() = LocationSource.remaining(location.latitude, location.longitude,
            sampleMs, SystemClock.elapsedRealtime())
        if (remaining() == 0L) {
            status = "Waiting for phone location"
            clearFix()
            return
        }
        if (update?.isActive == true) return
        val token = ++generation
        update = scope.launch {
            commands.withLock {
                if (token != generation || !listening || !providerEnabled || source != Source.HOST) return@withLock
                val argument = LocationSource.argument(true, "${location.latitude},${location.longitude}")
                hostFix.selected(source)
                val reply = if (argument != null && remaining() > 0) command(argument) else null
                if (token != generation) return@withLock
                val lifetime = remaining()
                if (reply?.ok != true || lifetime == 0L) {
                    status = "Waiting for phone location"
                    clearFix()
                    return@withLock
                }
                status = "Using phone location"
                expires?.cancel()
                expires = scope.launch {
                    delay(lifetime)
                    if (token == generation) {
                        status = "Waiting for phone location"
                        clearFix()
                    }
                }
            }
        }
    }

    private suspend fun command(argument: String = "") = withContext(Dispatchers.IO) {
        link.request(commandName, argument, timeoutSeconds = 5)
    }
}
