package com.rm.frond

import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.MalformedURLException
import java.net.Proxy
import java.net.ProxySelector
import java.net.Socket
import java.net.SocketTimeoutException
import java.net.URL
import java.net.UnknownHostException
import java.security.cert.CertificateException
import java.util.concurrent.ExecutionException
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.TimeoutException
import java.util.concurrent.atomic.AtomicReference
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.SSLException
import javax.net.ssl.SSLHandshakeException
import javax.net.ssl.SSLPeerUnverifiedException
import javax.net.ssl.SSLSocket
import javax.net.ssl.SSLSocketFactory

// The web service's fetcher on Android (common/web/Fetcher.h), called over JNI from frond-68k's web worker
// thread (WebFetcherJni.cpp). One HTTP/1.1 exchange on its own socket: no redirects, no cookies, the system's
// CA store with certificates and the host name always checked. The name is looked up once and the socket
// goes to an address from that answer, so with local sites blocked a changed DNS answer can't reach one.
// Error codes match FetchResponse::Error.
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

    // Name lookup and the system's HTTP proxy for a URL, if any; tests swap them.
    @Volatile internal var resolve: (String) -> Array<InetAddress> = { InetAddress.getAllByName(it) }
    @Volatile internal var proxyFor: (URL) -> InetSocketAddress? = { url ->
        try {
            ProxySelector.getDefault()?.select(url.toURI())?.firstOrNull { it.type() == Proxy.Type.HTTP }?.address() as? InetSocketAddress
        } catch (e: Exception) {
            null
        }
    }

    // Checks the native cancel flag every 200 ms and closes the socket when it is set or time is up, so a
    // blocked connect or read ends.
    private val watcher = Executors.newSingleThreadScheduledExecutor { Thread(it, "web-fetch-cancel").apply { isDaemon = true } }

    // Name lookups, each on its own thread so fetch can give up on one that stalls (getAllByName can't be
    // interrupted); an abandoned lookup ends when the system's resolver gives up.
    private val lookups = Executors.newCachedThreadPool { Thread(it, "web-fetch-lookup").apply { isDaemon = true } }

    private const val MAX_LINE = 16 * 1024
    private const val MAX_HEADER_LINES = 400

    // The core's cancel flag behind token; false for token 0 (tests).
    @JvmStatic private external fun cancelled(token: Long): Boolean

    @JvmStatic
    fun fetch(
        method: String, url: String, headers: Array<String>, body: ByteArray?, maxBody: Long, timeoutMs: Long,
        blockLocal: Boolean, cancelToken: Long,
    ): Result = fetch(method, url, headers, body, maxBody, timeoutMs, blockLocal) { cancelToken != 0L && cancelled(cancelToken) }

    private class Failed(val error: Int, message: String) : IOException(message)

    fun fetch(
        method: String, url: String, headers: Array<String>, body: ByteArray?, maxBody: Long, timeoutMs: Long,
        blockLocal: Boolean, isCancelled: () -> Boolean,
    ): Result {
        val deadline = System.nanoTime() + timeoutMs * 1_000_000
        fun left(): Int = ((deadline - System.nanoTime()) / 1_000_000).coerceIn(0, Int.MAX_VALUE.toLong()).toInt()
        val target = try {
            URL(url)
        } catch (e: MalformedURLException) {
            return Result(BAD_URL, e.message ?: "Bad address")
        }
        val https = target.protocol == "https"
        if (!https && target.protocol != "http") return Result(BAD_URL, "Only http and https")
        if (method != "GET" && method != "POST") return Result(BAD_URL, "Only GET and POST")
        val host = target.host
        var path = target.file.ifEmpty { "/" }
        if (host.isEmpty() || host.any { it <= ' ' || it.code >= 0x7f } || path.any { it < ' ' || it.code == 0x7f })
            return Result(BAD_URL, "Bad address")
        path = path.replace(" ", "%20")
        val port = if (target.port == -1) target.defaultPort else target.port
        // Through the system's proxy the proxy is what gets checked and connected to, as with curl.
        val proxy = proxyFor(target)
        val connectHost = proxy?.hostString ?: host.removePrefix("[").removeSuffix("]")
        val connectPort = proxy?.port ?: port
        // The one lookup: every address is checked, and only these are connected to. It runs under the
        // deadline and the cancel flag, checked every 200 ms.
        val lookup = resolve
        val pending = try {
            lookups.submit<Array<InetAddress>> { lookup(connectHost) }
        } catch (e: RuntimeException) {
            return Result(NETWORK, e.message ?: e.javaClass.simpleName)
        }
        val addresses = try {
            var found: Array<InetAddress>? = null
            while (found == null) {
                if (isCancelled()) return Result(CANCELLED)
                if (left() <= 0) return Result(TIMEOUT, "Name lookup timed out")
                found = try {
                    pending.get(minOf(left(), 200).coerceAtLeast(1).toLong(), TimeUnit.MILLISECONDS)
                } catch (_: TimeoutException) {
                    null
                }
            }
            found
        } catch (e: ExecutionException) {
            return when (val cause = e.cause) {
                is UnknownHostException -> Result(NO_HOST, cause.message ?: "Unknown host")
                is SecurityException -> Result(NETWORK, cause.message ?: "No network permission")
                else -> Result(NETWORK, cause?.message ?: "Name lookup failed")
            }
        } catch (e: InterruptedException) {
            Thread.currentThread().interrupt()
            return Result(CANCELLED)
        } finally {
            pending.cancel(true)
        }
        if (addresses.isEmpty()) return Result(NO_HOST, "Unknown host")
        if (blockLocal && addresses.any { isLocal(it.address) }) return Result(BLOCKED, "Local address")
        if (left() <= 0) return Result(TIMEOUT)
        val open = AtomicReference<Socket?>(null)
        // isCancelled reads the core's job, which is gone once fetch returns: the watcher only calls it
        // under `guard` while `done` is false, and fetch sets `done` under `guard` before it returns.
        val guard = Any()
        var done = false
        val watch = watcher.scheduleWithFixedDelay({
            synchronized(guard) {
                if (!done && (isCancelled() || left() <= 0)) try { open.get()?.close() } catch (_: IOException) {}
            }
        }, 200, 200, TimeUnit.MILLISECONDS)
        try {
            var socket: Socket? = null
            var lastError: IOException? = null
            for (address in addresses) {
                if (isCancelled() || left() <= 0) break
                val attempt = Socket()
                open.set(attempt)
                try {
                    attempt.connect(InetSocketAddress(address, connectPort), minOf(left(), 10_000).coerceAtLeast(1))
                    socket = attempt
                    break
                } catch (e: IOException) {
                    lastError = e
                    attempt.close()
                }
            }
            if (socket == null) throw lastError ?: SocketTimeoutException("Connect timed out")
            socket.soTimeout = left().coerceAtLeast(1)
            val authority = host + if (target.port != -1 && port != target.defaultPort) ":$port" else ""
            if (https && proxy != null) {
                val connect = "CONNECT $host:$port HTTP/1.1\r\nHost: $host:$port\r\n\r\n"
                socket.getOutputStream().apply { write(connect.toByteArray(Charsets.ISO_8859_1)); flush() }
                val input = socket.getInputStream()
                val status = line(input).split(' ')
                if (status.size < 2 || status[1] != "200") throw Failed(NETWORK, "The proxy refused the connection")
                var count = 0
                while (line(input).isNotEmpty()) if (++count > MAX_HEADER_LINES) throw Failed(NETWORK, "Too many headers")
            }
            if (https) {
                socket = secure(socket, host.removePrefix("[").removeSuffix("]"), port)
                open.set(socket)
            }
            val request = StringBuilder()
            // A plain HTTP proxy takes the whole URL.
            val requestTarget = if (proxy != null && !https) "http://$authority$path" else path
            request.append(method).append(' ').append(requestTarget).append(" HTTP/1.1\r\n")
            request.append("Host: ").append(authority).append("\r\n")
            var i = 0
            while (i + 1 < headers.size) {
                val name = headers[i]
                val value = headers[i + 1]
                i += 2
                if (name.isEmpty() || name.any { it <= ' ' || it == ':' || it.code >= 0x7f } || value.any { it == '\r' || it == '\n' }) continue
                if (name.lowercase() in setOf("host", "content-length", "connection", "transfer-encoding")) continue
                request.append(name).append(": ").append(value).append("\r\n")
            }
            request.append("Connection: close\r\n")
            val bytes = if (method == "POST") body ?: ByteArray(0) else null
            if (bytes != null) request.append("Content-Length: ").append(bytes.size).append("\r\n")
            request.append("\r\n")
            val output = socket.getOutputStream()
            output.write(request.toString().toByteArray(Charsets.ISO_8859_1))
            if (bytes != null) output.write(bytes)
            output.flush()
            return read(BufferedInputStream(socket.getInputStream()), method, maxBody, isCancelled)
        } catch (e: Failed) {
            return Result(e.error, e.message ?: "")
        } catch (e: IOException) {
            return when {
                isCancelled() -> Result(CANCELLED)
                left() <= 0 || e is SocketTimeoutException -> Result(TIMEOUT, e.message ?: "")
                e is SSLHandshakeException || e is SSLPeerUnverifiedException || e.cause is CertificateException ->
                    Result(CERTIFICATE, e.message ?: "")
                else -> Result(NETWORK, e.message ?: e.javaClass.simpleName)
            }
        } catch (e: RuntimeException) {
            return Result(NETWORK, e.message ?: e.javaClass.simpleName)
        } finally {
            synchronized(guard) { done = true }
            watch.cancel(false)
            try { open.get()?.close() } catch (_: IOException) {}
        }
    }

    // TLS over the connected socket: SNI and the certificate's name are the URL's host, not the address.
    private fun secure(raw: Socket, host: String, port: Int): SSLSocket {
        val tls = (SSLSocketFactory.getDefault() as SSLSocketFactory).createSocket(raw, host, port, true) as SSLSocket
        tls.sslParameters = tls.sslParameters.apply { endpointIdentificationAlgorithm = "HTTPS" }
        tls.startHandshake()
        // Android's own check as well; the JVM's default verifier refuses everything, and its handshake checked already.
        if (System.getProperty("java.vm.name").orEmpty().contains("Dalvik", ignoreCase = true) &&
            !HttpsURLConnection.getDefaultHostnameVerifier().verify(host, tls.session))
            throw SSLPeerUnverifiedException("Certificate is not for $host")
        return tls
    }

    private fun line(input: InputStream): String {
        val text = StringBuilder()
        while (true) {
            val c = input.read()
            if (c < 0) {
                if (text.isEmpty()) throw EOFException("Connection closed early")
                break
            }
            if (c == '\n'.code) break
            if (text.length >= MAX_LINE) throw Failed(NETWORK, "Reply line too long")
            text.append(c.toChar())
        }
        if (text.endsWith('\r')) text.setLength(text.length - 1)
        return text.toString()
    }

    private fun read(input: InputStream, method: String, maxBody: Long, isCancelled: () -> Boolean): Result {
        var status: Int
        val out = ArrayList<String>()
        var lines = 0
        while (true) {
            val first = line(input)
            val parts = first.split(' ', limit = 3)
            if (parts.size < 2 || !parts[0].startsWith("HTTP/1.") || parts[1].length != 3 || !parts[1].all { it.isDigit() })
                throw Failed(NETWORK, "Not an HTTP reply")
            status = parts[1].toInt()
            out.clear()
            while (true) {
                val header = line(input)
                if (header.isEmpty()) break
                if (++lines > MAX_HEADER_LINES * 2) throw Failed(NETWORK, "Too many headers")
                if ((header[0] == ' ' || header[0] == '\t') && out.isNotEmpty()) {
                    out[out.size - 1] = (out.last() + " " + header.trim()).take(8192)
                    continue
                }
                val colon = header.indexOf(':')
                if (colon <= 0 || out.size >= MAX_HEADER_LINES) continue
                out += listOf(header.substring(0, colon).trim().lowercase(), header.substring(colon + 1).trim().take(8192))
            }
            // An interim 1xx reply comes before the real one.
            if (status !in 100..199 || status == 101) break
        }
        fun values(name: String) = out.indices.filter { it % 2 == 0 && out[it] == name }.map { out[it + 1] }
        val data = ByteArrayOutputStream()
        val buffer = ByteArray(16 * 1024)
        fun copy(count: Long) {
            var rest = count
            while (rest > 0) {
                if (isCancelled()) throw Failed(CANCELLED, "")
                val got = input.read(buffer, 0, minOf(rest, buffer.size.toLong()).toInt())
                if (got < 0) throw Failed(NETWORK, "Connection closed early")
                if (data.size() + got > maxBody) throw Failed(TOO_BIG, "")
                data.write(buffer, 0, got)
                rest -= got
            }
        }
        val noBody = method == "HEAD" || status in 100..199 || status == 204 || status == 304
        val coding = values("transfer-encoding").joinToString(",").lowercase()
        val lengths = values("content-length").flatMap { it.split(',') }.map { it.trim() }.toSet()
        when {
            noBody -> {}
            coding.isNotEmpty() && coding.split(',').last().trim() == "chunked" -> {
                while (true) {
                    val sizeText = line(input).substringBefore(';').trim()
                    val size = sizeText.toLongOrNull(16)
                    if (size == null || size < 0 || sizeText.length > 15) throw Failed(NETWORK, "Bad chunk size")
                    if (size == 0L) break
                    if (data.size() + size > maxBody) throw Failed(TOO_BIG, "")
                    copy(size)
                    if (line(input).isNotEmpty()) throw Failed(NETWORK, "Bad chunk end")
                }
                var trailers = 0
                while (line(input).isNotEmpty()) if (++trailers > MAX_HEADER_LINES) throw Failed(NETWORK, "Too many trailers")
            }
            lengths.isNotEmpty() -> {
                val length = lengths.singleOrNull()?.toLongOrNull()
                if (length == null || length < 0) throw Failed(NETWORK, "Bad content length")
                if (length > maxBody) throw Failed(TOO_BIG, "")
                copy(length)
            }
            else -> {
                while (true) {
                    if (isCancelled()) throw Failed(CANCELLED, "")
                    val got = input.read(buffer)
                    if (got < 0) break
                    if (data.size() + got > maxBody) throw Failed(TOO_BIG, "")
                    data.write(buffer, 0, got)
                }
            }
        }
        return Result(NONE, "", status, out.toTypedArray(), data.toByteArray())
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
