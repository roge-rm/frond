package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Test

class HostInputTest {
    @Test fun savedTargets() {
        // Controller targets before HostInput, grouped by layout.
        val layouts = buildMap<String, String> {
            listOf(
                "sony-magic-link-pic2000", "sony-magic-link-pic1000",
            ).forEach { put(it, "app1|app2|power") }
            listOf(
                "motorola-envoy",
            ).forEach { put(it, "app1|power") }
            listOf(
                "palm-tx", "palm-tungsten-t5",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|app3|app4|menu|power") }
            listOf(
                "palm-lifedrive",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|app3|app4|menu|power|voice|rotate") }
            listOf(
                "palm-tungsten-t", "palm-tungsten-t2", "hp-ipaq-210", "dell-axim-x51v",
            ).forEach { put(it, "app1|app2|app3|app4|up|down|left|right|centre|power|voice") }
            listOf(
                "palm-tungsten-e", "palm-zire-71", "hp-ipaq-rx1950", "hp-ipaq-h4350",
            ).forEach { put(it, "app1|app2|app3|app4|up|down|left|right|centre|power") }
            listOf(
                "palm-zire-21",
            ).forEach { put(it, "app1|app2|up|down|power") }
            listOf(
                "palm-treo-600",
            ).forEach { put(it, "app1|app2|app3|up|down|left|right|centre|home|menu|power") }
            listOf(
                "palm-e2", "palm-tungsten-c", "palm-treo680", "palm-centro",
                "palm-treo700p", "palm-treo755p",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|app3|app4|home|menu|power") }
            listOf(
                "palm-e2-franken",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|app3|app4|home|menu") }
            listOf(
                "palm-zire-31", "palm-z22",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|home|menu|power") }
            listOf(
                "palm-tungsten-t3",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|app3|app4|power|voice") }
            listOf(
                "palm-treo650",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|app3|home|menu|power") }
            listOf(
                "palm-zire-72",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|app3|app4|home|menu|voice|power") }
            listOf(
                "sony-clie-ux50", "sony-clie-ux40",
            ).forEach { put(it, "app1|app2|app3|voice|power") }
            listOf(
                "sony-clie-th55",
            ).forEach { put(it, "app1|app2|app3|app4|voice|power") }
            listOf(
                "sony-clie-vz90",
            ).forEach { put(it, "app1|app2|app3|app4|home|power") }
            listOf(
                "sony-clie-tj25", "sony-clie-tj35", "sony-clie-tj27", "sony-clie-tj37",
            ).forEach { put(it, "left|right|app1|app2|app3|app4|home|menu|power|jog-up|jog-down|jog-press") }
            listOf(
                "sony-clie-tg50",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|home|power") }
            listOf(
                "sony-clie-nx70v", "sony-clie-nx60", "sony-clie-nx73v", "sony-clie-nx80v",
                "sony-clie-nz90",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|home|menu|power|voice|jog-up|jog-down|jog-press|back") }
            listOf(
                "pilot-professional", "pilot-personal", "pilot-1000", "pilot-5000",
                "pilot-2mb-upgrade", "pilot-original-2mb-upgrade", "palm-iii", "palm-iiix",
                "palm-iiie", "palm-iiixe", "visor", "visor-deluxe",
                "visor-solo", "visor-platinum", "visor-edge", "visor-prism",
                "visor-neo", "visor-pro", "palm-iiic", "palm-i705",
                "trgpro",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|power") }
            listOf(
                "treo-90", "treo-180", "treo-180g", "treo-270",
                "treo-300", "palm-v", "palm-vx", "palm-m100",
                "palm-m105", "palm-m125", "palm-m500", "ibm-workpad-c500",
                "palm-m505", "palm-m515", "palm-m130", "palm-m520",
            ).forEach { put(it, "up|down|app1|app2|app3|app4") }
            listOf(
                "alphasmart-dana", "alphasmart-dana-wireless", "newton-omp", "sharp-pi7000",
                "siemens-notephone", "newton-mp110", "newton-mp120", "motorola-marco",
                "newton-mp130", "newton-j1", "apple-emate300", "newton-mp2000",
                "newton-mp2100", "sharp-zaurus-sl-a300", "sharp-zaurus-sl-b500", "psion-series7",
                "psion-netbook", "psion-netpad", "sonyericsson-p900", "sonyericsson-p800",
                "nokia-9000", "nokia-9000i", "nokia-9110", "nokia-9110i",
                "sonyericsson-p910", "nokia-9210", "nokia-9210i", "nokia-9300", "nokia-9300i", "nokia-9500", "nokia-e90",
                "sharp-zaurus-sl-5500", "newton-notepad", "newton-lindy",
            ).forEach { put(it, "") }
            listOf(
                "tapwave-zodiac-2", "tapwave-zodiac-1",
            ).forEach { put(it, "up|down|left|right|stick-press|app1|app2|app3|app4|home|function|trigger-left|trigger-right") }
            listOf(
                "sony-clie-t415", "sony-clie-n600c", "sony-clie-n610c", "sony-clie-t600c",
                "sony-clie-t615c", "sony-clie-t625c", "sony-clie-sj22", "sony-clie-sl10",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|jog-up|jog-down|jog-press|back") }
            listOf(
                "sony-clie-s300", "sony-clie-s320", "sony-clie-s360",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|jog-up|jog-down|jog-press") }
            listOf(
                "palm-vii", "palm-vii-ez", "palm-viix",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|power|antenna") }
            listOf(
                "acer-s11",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|power|voice") }
            listOf(
                "handera-330", "sony-clie-nr70v", "sony-clie-nr70", "sony-clie-t650c",
                "sony-clie-t675c", "sony-clie-sj33",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|power|jog-up|jog-down|jog-press|back") }
            listOf(
                "legend-p168",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|power|jog-up|jog-down|jog-press") }
            listOf(
                "sony-clie-n700c", "sony-clie-n710c", "sony-clie-n770c",
            ).forEach { put(it, "up|down|app1|app2|app3|app4|power|jog-up|jog-down|jog-press|back|hold") }
            listOf(
                "palm-tungsten-w",
            ).forEach { put(it, "up|down|left|right|centre|app1|app2|app3|app4|power") }
            listOf(
                "hp-ipaq-rx5915",
            ).forEach { put(it, "app1|app2|app3|app4|up|down|left|right|centre|home|back|power|voice") }
            listOf(
                "nokia-770", "nokia-n800", "nokia-n810",
            ).forEach { put(it, "up|down|left|right|centre|back|app1|app2|app3|app4|home|power") }
            listOf(
                "nokia-n900",
            ).forEach { put(it, "up|down|left|right|app1|app2|app3|app4|power") }
            listOf(
                "sharp-zaurus-sl-c3000", "sharp-zaurus-sl-c1000", "sharp-zaurus-sl-c3100", "sharp-zaurus-sl-c3200",
                "sharp-zaurus-sl-c700", "sharp-zaurus-sl-c750", "sharp-zaurus-sl-c760", "sharp-zaurus-sl-c860",
            ).forEach { put(it, "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power") }
            listOf(
                "sharp-zaurus-sl-6000l",
            ).forEach { put(it, "app1|app2|app3|app4|up|down|left|right|centre|home|back|power") }
            listOf(
                "psion-revo", "psion-revo-plus", "psion-revo-618c", "psion-3",
                "acorn-pocket-book", "psion-3a", "acorn-pocket-book-2", "psion-3c",
                "psion-3mx", "psion-siena", "psion-workabout", "psion-workabout-mx",
                "hp-360lx", "hp-jornada-720", "hp-jornada-728", "hp-jornada-820",
                "magiccap-hix300",
            ).forEach { put(it, "power") }
            listOf(
                "psion-series5", "psion-5mx", "psion-mc218", "psion-5mx-pro",
            ).forEach { put(it, "up|down|left|right|psion-enter|power|psion-record|psion-play|psion-stop") }
            listOf(
                "oregon-osaris", "geofox-one",
            ).forEach { put(it, "up|down|left|right|psion-enter|power") }
            listOf(
                "microsoft-device-emulator",
            ).forEach { put(it, "up|down|left|right|centre|home|back|app1|app2|app3|app4|power") }
        }
        val phones = mutableSetOf<String>()
        for (d in Device.entries) {
            val input = d.hostInput
            val menu = d.id in setOf("palm-tungsten-c", "palm-treo-600", "palm-treo650", "palm-treo680",
                "palm-treo700p", "palm-treo755p", "palm-centro")
            assertEquals(d.id, if (menu) (1 shl 30) or 101 else 0, PalmButtons.sdlKey(PalmButton.MENU, d))
            assertEquals(d.id, d.keyboardChoice, input.keyboard)
            assertEquals(d.id, d.serialKeyboard, input.serialKeyboard)
            assertEquals(d.id, d.infraredKeyboard, input.infraredKeyboard)
            assertEquals(d.id, d.clieGamepad, input.gamepad)
            assertEquals(d.id, d.zodiac, input.analogue)
            assertEquals(d.id, d.zaurus && !d.zaurusTosa, input.remote)
            val targets = (layouts[d.id] ?: d.buttonsText).split('|').mapNotNull { PalmButton.byId(it) }
            assertEquals(d.id, targets, PalmButton.listed(d))
            if (d.rita || d.folds || d.nokiaGeos) {
                phones += d.id
                assertEquals(d.id, emptyList<PalmButton>(), targets)
            }
            for (button in PalmButton.entries) {
                val expected = button.takeIf { it in targets || d.clieGamepad &&
                    (it in PalmButton.PAD || it in PalmButton.PAD_SHARED) }
                val saved = "96:${button.id}"
                val map = ControllerMap.decode(saved, d)
                assertEquals(d.id, expected, map.keys[96])
                assertEquals(d.id, if (expected != null) saved else "", map.encode())
            }
        }
        assertEquals(13, phones.size)
    }
}
