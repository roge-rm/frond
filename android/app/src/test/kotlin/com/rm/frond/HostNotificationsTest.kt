package com.rm.frond

import org.junit.Assert.*
import org.junit.Test

class HostNotificationsTest {
    @Test fun motorRouting() {
        for (device in Device.entries)
            assertEquals(device.id, device.vibrate || device.springboard, device.vibrateOutput)
        for (bits in 0..7) assertEquals(bits == 7,
            HostNotifications.active(bits and 1 != 0, bits and 2 != 0, bits and 4 != 0))
    }

    @Test fun ledMasks() {
        val masks = buildMap<String, Int> {
            listOf(
                "sony-magic-link-pic1000", "sony-magic-link-pic2000", "motorola-envoy", "magiccap-hix300",
                "palm-tx", "palm-tungsten-t5", "palm-lifedrive", "palm-tungsten-t",
                "palm-tungsten-t2", "palm-tungsten-e", "palm-zire-21", "palm-zire-71",
                "palm-treo-600", "palm-e2", "palm-e2-franken", "repalm",
                "palm-zire-31", "palm-treo680", "palm-centro", "palm-z22",
                "palm-zire-72", "sony-clie-tg50", "sony-clie-nx70v", "sony-clie-nx60",
                "sony-clie-nx73v", "sony-clie-nx80v", "sony-clie-nz90", "pilot-professional",
                "pilot-personal", "pilot-1000", "pilot-5000", "pilot-2mb-upgrade",
                "pilot-original-2mb-upgrade", "palm-iii", "palm-iiix", "palm-iiie",
                "palm-iiixe", "visor", "visor-deluxe", "visor-solo",
                "visor-platinum", "visor-prism", "visor-neo", "visor-pro",
                "palm-v", "palm-vx", "palm-m100", "palm-m105",
                "palm-m125", "palm-iiic", "palm-m130", "sony-clie-s300",
                "sony-clie-s320", "sony-clie-s360", "sony-clie-n600c", "sony-clie-n610c",
                "sony-clie-sl10", "palm-vii", "palm-vii-ez", "palm-viix",
                "trgpro", "handera-330", "legend-p168", "sony-clie-n700c",
                "sony-clie-n710c", "sony-clie-n770c", "nokia-770", "nokia-n800",
                "nokia-n810", "nokia-n900", "newton-notepad", "newton-omp",
                "sharp-pi7000", "siemens-notephone", "newton-mp110", "newton-mp120",
                "motorola-marco", "newton-lindy", "newton-mp130", "newton-j1",
                "apple-emate300", "newton-mp2000", "newton-mp2100", "sharp-zaurus-sl-a300",
                "sharp-zaurus-sl-c3000", "sharp-zaurus-sl-c1000", "sharp-zaurus-sl-c3100", "sharp-zaurus-sl-c3200",
                "sharp-zaurus-sl-b500", "sharp-zaurus-sl-c700", "sharp-zaurus-sl-c750", "sharp-zaurus-sl-c760",
                "sharp-zaurus-sl-c860", "sharp-zaurus-sl-6000l", "psion-3", "acorn-pocket-book",
                "psion-3a", "acorn-pocket-book-2", "psion-3c", "psion-3mx",
                "psion-siena", "psion-workabout", "psion-workabout-mx", "psion-series5",
                "oregon-osaris", "geofox-one", "sonyericsson-p900", "sonyericsson-p800",
                "nokia-9000", "nokia-9000i", "nokia-9110", "nokia-9110i",
                "sonyericsson-p910", "nokia-9210", "nokia-9210i", "nokia-9300", "nokia-9300i", "nokia-9500", "nokia-e90",
                "hp-360lx", "sharp-zaurus-sl-5500", "hp-jornada-720", "hp-jornada-728",
                "hp-jornada-820", "casio-be300",
            ).forEach { put(it, 0) }
            listOf(
                "palm-tungsten-c", "palm-tungsten-t3", "visor-edge", "treo-90",
                "palm-m500", "ibm-workpad-c500", "palm-m505", "palm-m515",
                "palm-m520", "acer-s11",
            ).forEach { put(it, 1) }
            listOf(
                "psion-revo", "psion-revo-plus", "psion-revo-618c",
            ).forEach { put(it, 2) }
            listOf(
                "palm-treo650", "palm-treo700p", "palm-treo755p", "sony-clie-ux50",
                "sony-clie-ux40", "sony-clie-th55", "sony-clie-vz90", "sony-clie-tj25",
                "sony-clie-tj35", "sony-clie-tj27", "sony-clie-tj37", "treo-180",
                "treo-180g", "treo-270", "treo-300", "alphasmart-dana",
                "alphasmart-dana-wireless", "tapwave-zodiac-2", "tapwave-zodiac-1", "sony-clie-t415",
                "sony-clie-t600c", "sony-clie-t615c", "sony-clie-t625c", "sony-clie-sj22",
                "palm-i705", "sony-clie-nr70v", "sony-clie-nr70", "sony-clie-t650c",
                "sony-clie-t675c", "sony-clie-sj33", "palm-tungsten-w", "hp-ipaq-210",
                "hp-ipaq-rx1950", "hp-ipaq-rx5915", "psion-5mx", "psion-mc218",
                "psion-5mx-pro", "psion-series7", "psion-netbook", "psion-netpad",
                "hp-ipaq-h4350", "dell-axim-x51v", "microsoft-device-emulator",
            ).forEach { put(it, 3) }
        }
        for (device in Device.entries)
            assertEquals(device.id, masks.getValue(device.id), HostNotifications.colours(device.id))
    }

    @Test fun incomingOnly() {
        fun row(id: Long, from: String = "peer", to: String = "selected") =
            MessagingCentre.Message(id, from, to, "", 0, 0, false, false)
        val incoming = HostNotifications.Incoming()
        fun refresh(vararg rows: MessagingCentre.Message) = incoming.refresh("selected", rows.toList())
        assertFalse(refresh(row(1)))
        assertFalse(refresh(row(1).copy(state = 1), row(2, "selected", "peer"), row(3, MessagingCentre.centreNumber)))
        assertTrue(refresh(row(4), row(5)))
        assertFalse(refresh())
        assertFalse(refresh(row(5)))
        assertFalse(HostNotifications.Incoming().refresh("selected", listOf(row(6))))
    }

    @Test fun publicPrintNotice() {
        assertEquals("Print ready", PrintNotices.publicTitle)
        assertEquals("print", PrintNotices.CHANNEL)
    }
}
