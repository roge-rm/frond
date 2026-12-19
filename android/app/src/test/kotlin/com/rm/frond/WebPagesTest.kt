package com.rm.frond

import com.sun.net.httpserver.HttpServer
import java.io.File
import java.net.InetAddress
import java.net.InetSocketAddress
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class WebPagesTest {
    private val treo300 = checkNotNull(Device.byId("treo-300"))

    @Test fun offeredOnTheFourSpinTreosOnly() {
        for (id in listOf("treo-180", "treo-180g", "treo-270", "treo-300")) assertTrue(id, checkNotNull(Device.byId(id)).webPages)
        for (id in listOf("treo-90", "palm-treo650", "palm-tx")) assertFalse(id, checkNotNull(Device.byId(id)).webPages)
    }

    @Test fun onAndAllowedByDefaultAndSavedOnlyWhenChanged() {
        val fresh = MachineSettings.defaults(treo300)
        assertTrue(fresh.webPages)
        assertFalse(fresh.webBlockLocal)
        assertFalse(fresh.json().has("webPages") || fresh.json().has("webBlockLocal"))
        // Settings from before Web pages read as on, local sites allowed.
        val old = MachineSettings.from(JSONObject().put("engine", "exact"))
        assertTrue(old.webPages && !old.webBlockLocal)
        val changed = fresh.copy(webPages = false, webBlockLocal = true)
        val back = MachineSettings.from(JSONObject(changed.json().toString()))
        assertFalse(back.webPages)
        assertTrue(back.webBlockLocal)
    }

    @Test fun coreArguments() {
        val folder = File("/data/machine")
        val fresh = MachineSettings.defaults(treo300)
        assertEquals(listOf("--web-cookies", File(folder, "web-cookies.txt").path), fresh.webPagesArguments(folder))
        assertEquals(emptyList<String>(), fresh.webPagesArguments(null))
        assertEquals(listOf("--web-cookies", File(folder, "web-cookies.txt").path, "--web-block-local"),
            fresh.copy(webBlockLocal = true).webPagesArguments(folder))
        assertEquals(listOf("--no-web-pages"), fresh.copy(webPages = false, webBlockLocal = true).webPagesArguments(folder))
    }

    @Test fun settingsFileRoundTrip() {
        for (value in listOf(true, false)) {
            val changed = MachineSettings.defaults(treo300).copy(webPages = value, webBlockLocal = !value)
            val text = SettingsFile.fileText(null, listOf(SettingsFile.machineEntry("Treo", treo300.id, changed, null)))
            val parsed = SettingsFile.parse(text)
            assertNull(parsed.error)
            val got = SettingsFile.applyMachine(MachineSettings.defaults(treo300).copy(webPages = !value, webBlockLocal = value),
                parsed.machines.single(), treo300)
            assertEquals(value, got.webPages)
            assertEquals(!value, got.webBlockLocal)
        }
    }

    @Test fun localAddressesMatchTheCore() {
        for (local in listOf("127.0.0.1", "127.1.2.3", "10.0.0.1", "172.16.0.1", "172.31.255.255", "192.168.1.1", "169.254.1.1",
            "100.64.0.1", "0.0.0.0", "224.0.0.1", "255.255.255.255", "::1", "::", "fe80::1", "fd12:3456::1", "fc00::1", "ff02::1",
            "::ffff:192.168.0.1", "64:ff9b::a00:1", "2002:c0a8:101::1"))
            assertTrue(local, WebFetcher.isLocal(InetAddress.getByName(local).address))
        for (other in listOf("8.8.8.8", "172.32.0.1", "172.15.0.1", "100.128.0.1", "192.169.0.1", "1.1.1.1", "2001:4860::8888",
            "::ffff:8.8.8.8", "2002:808:808::1"))
            assertFalse(other, WebFetcher.isLocal(InetAddress.getByName(other).address))
    }

    private val hits = java.util.concurrent.atomic.AtomicInteger()

    @Test fun fetchesOneExchangeAndBlocksLocalHosts() {
        val server = HttpServer.create(InetSocketAddress(InetAddress.getLoopbackAddress(), 0), 0)
        server.createContext("/") { exchange ->
            val path = exchange.requestURI.path
            val cookie = exchange.requestHeaders.getFirst("Cookie") ?: ""
            when (path) {
                "/start" -> {
                    exchange.responseHeaders.add("Location", "/next")
                    exchange.responseHeaders.add("Set-Cookie", "a=1")
                    exchange.responseHeaders.add("Set-Cookie", "b=2")
                    exchange.sendResponseHeaders(302, -1)
                }
                "/post" -> {
                    val body = exchange.requestBody.readBytes()
                    exchange.responseHeaders.add("Content-Type", "text/plain")
                    exchange.sendResponseHeaders(200, body.size.toLong())
                    exchange.responseBody.write(body)
                }
                "/host" -> {
                    hits.incrementAndGet()
                    val text = (exchange.requestHeaders.getFirst("Host") ?: "").toByteArray()
                    exchange.sendResponseHeaders(200, text.size.toLong())
                    exchange.responseBody.write(text)
                }
                "/chunked" -> {
                    exchange.sendResponseHeaders(200, 0)
                    repeat(3) { exchange.responseBody.write("part$it ".toByteArray()); exchange.responseBody.flush() }
                }
                "/big" -> {
                    exchange.sendResponseHeaders(200, 50_000)
                    exchange.responseBody.write(ByteArray(50_000))
                }
                "/slow" -> {
                    Thread.sleep(3000)
                    exchange.sendResponseHeaders(200, -1)
                }
                else -> {
                    val text = "missing $cookie".toByteArray()
                    exchange.sendResponseHeaders(404, text.size.toLong())
                    exchange.responseBody.write(text)
                }
            }
            exchange.close()
        }
        server.executor = java.util.concurrent.Executors.newCachedThreadPool()
        server.start()
        try {
            val base = "http://127.0.0.1:${server.address.port}"
            val agent = arrayOf("User-Agent", "Blazer/2.1.4 (Color; 8-bit)")
            var r = WebFetcher.fetch("GET", "$base/start", agent, null, 10_000, 5000, false) { false }
            assertEquals(WebFetcher.NONE, r.error)
            assertEquals(302, r.status)
            val headers = r.headers.toList().chunked(2)
            assertTrue(headers.contains(listOf("location", "/next")))
            assertEquals(2, headers.count { it[0] == "set-cookie" })
            r = WebFetcher.fetch("GET", "$base/start", agent, null, 10_000, 5000, false) { false }
            assertEquals("no redirects followed, no cookie engine", 302, r.status)
            r = WebFetcher.fetch("GET", "$base/nothing", agent, null, 10_000, 5000, false) { false }
            assertEquals(404, r.status)
            assertEquals("missing ", String(r.body))
            r = WebFetcher.fetch("POST", "$base/post", arrayOf("Content-Type", "application/x-www-form-urlencoded"), "q=1&r=2".toByteArray(), 10_000, 5000, false) { false }
            assertEquals("q=1&r=2", String(r.body))
            assertEquals(WebFetcher.TOO_BIG, WebFetcher.fetch("GET", "$base/big", agent, null, 10_000, 5000, false) { false }.error)
            assertEquals(WebFetcher.BLOCKED, WebFetcher.fetch("GET", "$base/start", agent, null, 10_000, 5000, true) { false }.error)
            assertEquals(WebFetcher.BLOCKED,
                WebFetcher.fetch("GET", "http://localhost:${server.address.port}/start", agent, null, 10_000, 5000, true) { false }.error)
            assertEquals(WebFetcher.BAD_URL, WebFetcher.fetch("GET", "ftp://example.com/", agent, null, 10_000, 5000, false) { false }.error)
            r = WebFetcher.fetch("GET", "$base/chunked", agent, null, 10_000, 5000, false) { false }
            assertEquals("part0 part1 part2 ", String(r.body))
            assertEquals(WebFetcher.TOO_BIG, WebFetcher.fetch("GET", "$base/chunked", agent, null, 10, 5000, false) { false }.error)

            // One lookup: the socket goes to the address it gave, the request names the host.
            val lookups = java.util.concurrent.atomic.AtomicInteger()
            val system = WebFetcher.resolve
            val proxies = WebFetcher.proxyFor
            try {
                WebFetcher.resolve = { name ->
                    lookups.incrementAndGet()
                    if (name == "pinned.test") arrayOf(InetAddress.getLoopbackAddress()) else system(name)
                }
                r = WebFetcher.fetch("GET", "http://pinned.test:${server.address.port}/host", agent, null, 10_000, 5000, false) { false }
                assertEquals(200, r.status)
                assertEquals("pinned.test:${server.address.port}", String(r.body))
                assertEquals(1, lookups.get())

                // A name that answers with a public address and then a local one: checked once, and the
                // connection goes to the checked address, so the local server never sees it.
                lookups.set(0)
                hits.set(0)
                WebFetcher.resolve = { _ ->
                    if (lookups.getAndIncrement() == 0) arrayOf(InetAddress.getByName("192.0.2.1"))
                    else arrayOf(InetAddress.getLoopbackAddress())
                }
                r = WebFetcher.fetch("GET", "http://rebind.test:${server.address.port}/host", agent, null, 10_000, 800, true) { false }
                assertTrue(r.error == WebFetcher.TIMEOUT || r.error == WebFetcher.NETWORK)
                assertEquals(1, lookups.get())
                assertEquals(0, hits.get())
                // Any local address in the answer blocks it.
                WebFetcher.resolve = { _ -> arrayOf(InetAddress.getByName("192.0.2.1"), InetAddress.getLoopbackAddress()) }
                assertEquals(WebFetcher.BLOCKED,
                    WebFetcher.fetch("GET", "http://mixed.test:${server.address.port}/host", agent, null, 10_000, 800, true) { false }.error)
                assertEquals(0, hits.get())
                // Through a proxy the proxy gets the whole URL, and it's the proxy that is checked.
                WebFetcher.resolve = system
                WebFetcher.proxyFor = { InetSocketAddress("127.0.0.1", server.address.port) }
                r = WebFetcher.fetch("GET", "http://via.proxy.test/host", agent, null, 10_000, 5000, false) { false }
                assertEquals(200, r.status)
                assertEquals("via.proxy.test", String(r.body))
                assertEquals(WebFetcher.BLOCKED, WebFetcher.fetch("GET", "http://via.proxy.test/host", agent, null, 10_000, 5000, true) { false }.error)
            } finally {
                WebFetcher.resolve = system
                WebFetcher.proxyFor = proxies
            }
            var start = System.nanoTime()
            assertEquals(WebFetcher.TIMEOUT, WebFetcher.fetch("GET", "$base/slow", agent, null, 10_000, 600, false) { false }.error)
            assertTrue((System.nanoTime() - start) / 1_000_000 < 2500)
            start = System.nanoTime()
            val stop = start + 400_000_000
            assertEquals(WebFetcher.CANCELLED, WebFetcher.fetch("GET", "$base/slow", agent, null, 10_000, 10_000, false) { System.nanoTime() > stop }.error)
            assertTrue((System.nanoTime() - start) / 1_000_000 < 2500)
        } finally {
            server.stop(0)
        }
    }

    // A lookup that never answers gives up at the deadline or on cancel.
    @Test fun stalledLookupEndsOnDeadlineAndCancel() {
        val system = WebFetcher.resolve
        val release = java.util.concurrent.CountDownLatch(1)
        try {
            WebFetcher.resolve = { _ -> release.await(); arrayOf(InetAddress.getLoopbackAddress()) }
            var start = System.nanoTime()
            assertEquals(WebFetcher.TIMEOUT, WebFetcher.fetch("GET", "http://stall.test/", emptyArray(), null, 10_000, 500, false) { false }.error)
            assertTrue((System.nanoTime() - start) / 1_000_000 < 2000)
            start = System.nanoTime()
            val stop = start + 300_000_000
            assertEquals(WebFetcher.CANCELLED,
                WebFetcher.fetch("GET", "http://stall.test/", emptyArray(), null, 10_000, 60_000, false) { System.nanoTime() > stop }.error)
            assertTrue((System.nanoTime() - start) / 1_000_000 < 2000)
        } finally {
            release.countDown()
            WebFetcher.resolve = system
        }
    }

    // The cancel check reads the core's job, so the watcher never calls it once fetch has returned.
    @Test fun watcherStopsAskingOnceFetchReturns() {
        val server = HttpServer.create(InetSocketAddress(InetAddress.getLoopbackAddress(), 0), 0)
        server.createContext("/") { exchange ->
            Thread.sleep(450)
            exchange.sendResponseHeaders(200, -1)
            exchange.close()
        }
        server.executor = java.util.concurrent.Executors.newCachedThreadPool()
        server.start()
        try {
            val returned = java.util.concurrent.atomic.AtomicBoolean(false)
            val late = java.util.concurrent.atomic.AtomicInteger()
            val asked = java.util.concurrent.atomic.AtomicInteger()
            repeat(3) {
                returned.set(false)
                val r = WebFetcher.fetch("GET", "http://127.0.0.1:${server.address.port}/", emptyArray(), null, 10_000, 5000, false) {
                    asked.incrementAndGet()
                    if (returned.get()) late.incrementAndGet()
                    false
                }
                returned.set(true)
                assertEquals(200, r.status)
            }
            Thread.sleep(600)
            assertTrue(asked.get() > 0)
            assertEquals(0, late.get())
        } finally {
            server.stop(0)
        }
    }
}
