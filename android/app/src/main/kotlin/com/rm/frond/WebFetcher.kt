package com.rm.frond

import java.io.ByteArrayOutputStream
import java.io.IOException
import java.net.HttpURLConnection
import java.net.InetAddress
import java.net.MalformedURLException
import java.net.SocketTimeoutException
import java.net.URL
import java.net.UnknownHostException
import java.security.cert.CertificateException
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import javax.net.ssl.SSLHandshakeException
import javax.net.ssl.SSLPeerUnverifiedException

// The web service's fetcher on Android (common/web/Fetcher.h), called over JNI from frond-68k's web worker
// thread (WebFetcherJni.cpp). One HTTP exchange: no redirects, no cookies, the system's CA store with
// certificates always checked. Error codes match FetchResponse::Error.
object WebFetcher {
    const val NONE = 0
    const val NETWORK = 1
    const val NO_HOST = 2
    const val TIMEOUT = 3
    const val TOO_BIG = 4
    const val CERTIFICATE = 5
    const val CANCELLED = 6
    const val BAD_URL = 7
    const val BLOCKED = 8

    class Result(
        @JvmField val error: Int,
        @JvmField val detail: String = "",
        @JvmField val status: Int = 0,
        // Name, value, name, value..., names lowercase, repeats kept.
        @JvmField val headers: Array<String> = emptyArray(),
        @JvmField val body: ByteArray = ByteArray(0),
    )

    // Checks the native cancel flag every 200 ms and drops the connection when it is set, so a blocked read ends.
    private val watcher = Executors.newSingleThreadScheduledExecutor { Thread(it, "web-fetch-cancel").apply { isDaemon = true } }

    // The core's cancel flag behind token; false for token 0 (tests).
    @JvmStatic private external fun cancelled(token: Long): Boolean

    @JvmStatic
    fun fetch(
        method: String, url: String, headers: Array<String>, body: ByteArray?, maxBody: Long, timeoutMs: Long,
        blockLocal: Boolean, cancelToken: Long,
    ): Result = fetch(method, url, headers, body, maxBody, timeoutMs, blockLocal) { cancelToken != 0L && cancelled(cancelToken) }

    fun fetch(
        method: String, url: String, headers: Array<String>, body: ByteArray?, maxBody: Long, timeoutMs: Long,
        blockLocal: Boolean, isCancelled: () -> Boolean,
    ): Result {
        val deadline = System.nanoTime() + timeoutMs * 1_000_000
        fun left(): Int = ((deadline - System.nanoTime()) / 1_000_000).coerceIn(0, Int.MAX_VALUE.toLong()).toInt()
        val target = try {
            URL(url).also { if (it.protocol != "http" && it.protocol != "https") return Result(BAD_URL, "Only http and https") }
        } catch (e: MalformedURLException) {
            return Result(BAD_URL, e.message ?: "Bad address")
        }
        if (blockLocal) {
            // Every address the name has now; the connection looks the name up again, usually from the same cache.
            val addresses = try {
                InetAddress.getAllByName(target.host)
            } catch (e: UnknownHostException) {
                return Result(NO_HOST, e.message ?: "Unknown host")
            }
            if (addresses.any { isLocal(it.address) }) return Result(BLOCKED, "Local address")
        }
        if (left() <= 0) return Result(TIMEOUT)
        val connection = AtomicReference<HttpURLConnection?>(null)
        val watch = watcher.scheduleWithFixedDelay({
            if (isCancelled() || left() <= 0) connection.get()?.disconnect()
        }, 200, 200, TimeUnit.MILLISECONDS)
        try {
            val open = target.openConnection() as HttpURLConnection
            connection.set(open)
            open.instanceFollowRedirects = false
            open.useCaches = false
            open.connectTimeout = minOf(left(), 10_000).coerceAtLeast(1)
            open.readTimeout = left().coerceAtLeast(1)
            open.requestMethod = method
            var i = 0
            while (i + 1 < headers.size) {
                val name = headers[i]
                val value = headers[i + 1]
                i += 2
                if (name.any { it == '\r' || it == '\n' || it == ':' } || value.any { it == '\r' || it == '\n' }) continue
                open.addRequestProperty(name, value)
            }
            if (method == "POST") {
                val bytes = body ?: ByteArray(0)
                open.doOutput = true
                open.setFixedLengthStreamingMode(bytes.size)
                open.outputStream.use { it.write(bytes) }
            }
            val status = open.responseCode
            val out = ArrayList<String>()
            for ((name, values) in open.headerFields) {
                if (name == null || out.size >= 400) continue
                for (value in values) out += listOf(name.lowercase(), value.take(8192))
            }
            val stream = if (status >= 400) open.errorStream else open.inputStream
            val data = ByteArrayOutputStream()
            if (stream != null) stream.use {
                val buffer = ByteArray(16 * 1024)
                while (true) {
                    if (isCancelled()) return Result(CANCELLED)
                    val count = it.read(buffer)
                    if (count < 0) break
                    if (data.size() + count > maxBody) return Result(TOO_BIG)
                    data.write(buffer, 0, count)
                }
            }
            return Result(NONE, "", status, out.toTypedArray(), data.toByteArray())
        } catch (e: IOException) {
            return when {
                isCancelled() -> Result(CANCELLED)
                left() <= 0 || e is SocketTimeoutException -> Result(TIMEOUT, e.message ?: "")
                e is UnknownHostException -> Result(NO_HOST, e.message ?: "")
                e is SSLHandshakeException || e is SSLPeerUnverifiedException || e.cause is CertificateException ->
                    Result(CERTIFICATE, e.message ?: "")
                else -> Result(NETWORK, e.message ?: e.javaClass.simpleName)
            }
        } catch (e: RuntimeException) {
            return Result(NETWORK, e.message ?: e.javaClass.simpleName)
        } finally {
            watch.cancel(false)
            connection.get()?.disconnect()
        }
    }

    private fun localIpv4(a: Int, b: Int, c: Int): Boolean =
        a == 0 || a == 10 || a == 127 || (a == 100 && (b and 0xc0) == 64) || (a == 169 && b == 254) ||
            (a == 172 && (b and 0xf0) == 16) || (a == 192 && b == 168) || (a == 192 && b == 0 && c == 0) ||
            (a == 198 && (b and 0xfe) == 18) || a >= 224

    // The same addresses as the core's IsLocalAddress: loopback, private, link-local, CGNAT, unspecified,
    // multicast and the IPv6 forms that carry one of those IPv4 addresses.
    fun isLocal(address: ByteArray): Boolean {
        val a = address.map { it.toInt() and 0xff }
        if (a.size == 4) return localIpv4(a[0], a[1], a[2])
        if (a.size != 16) return true
        val zeroTo10 = (0 until 10).all { a[it] == 0 }
        if (zeroTo10 && ((a[10] == 0xff && a[11] == 0xff) || (a[10] == 0 && a[11] == 0)) &&
            (a[10] != 0 || a[12] != 0 || a[13] != 0 || a[14] != 0 || a[15] > 1)) return localIpv4(a[12], a[13], a[14])
        if (zeroTo10 && (10 until 15).all { a[it] == 0 } && a[15] <= 1) return true
        if ((a[0] and 0xfe) == 0xfc) return true
        if (a[0] == 0xfe && (a[1] and 0xc0) == 0x80) return true
        if (a[0] == 0xfe && (a[1] and 0xc0) == 0xc0) return true
        if (a[0] == 0xff) return true
        if (a[0] == 0 && a[1] == 0x64 && a[2] == 0xff && a[3] == 0x9b && (4 until 12).all { a[it] == 0 }) return localIpv4(a[12], a[13], a[14])
        if (a[0] == 0x20 && a[1] == 0x02) return localIpv4(a[2], a[3], a[4])
        return false
    }
}
