package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class DevicePickerTest {
    private fun ids(group: String) = DevicePicker.groups().first { it.first == group }.second.map { it.id }

    @Test fun groupsInOrder() {
        assertEquals(listOf("Palm OS 5", "Palm classic", "Handspring", "Sony CLIÉ", "Tapwave", "Dell", "HP", "AlphaSmart", "IBM", "Sharp", "Psion", "Microsoft", "Nokia", "Magic Cap", "Sony Ericsson", "Newton"), DevicePicker.groups().map { it.first })
    }

    @Test fun everyDeviceHasAGroupAndADate() {
        for (d in Device.shown) {
            assertTrue("${d.id} has no group", d.group in deviceGroups)
            // Month 00 when only the year is known.
            if (!d.deviceEmulator && d.id != "newton-j1")
                assertTrue("${d.id} has no release date", d.released / 100 in 1991..2010 && d.released % 100 in 0..12)
        }
        assertEquals(Device.shown.size, DevicePicker.groups().sumOf { it.second.size })
    }

    @Test fun magicCapGroupOffersQualifiedDevices() {
        val expected = setOf(
            "sony-magic-link-pic1000", "sony-magic-link-pic2000", "motorola-envoy", "magiccap-hix300",
        )
        val groups = DevicePicker.groups(Device.shown + stagedFirmwareDevices)
        val magicCap = groups.single { it.first == "Magic Cap" }.second
        assertEquals(expected, magicCap.map { it.id }.toSet())
        assertEquals(setOf("sony-magic-link-pic2000", "motorola-envoy"),
            magicCap.filter { Device.byId(it.id) != null }.map { it.id }.toSet())
        assertTrue(magicCap.filter { it.id in setOf("sony-magic-link-pic1000", "magiccap-hix300") }
            .all { it in stagedFirmwareDevices })
    }

    @Test fun psionsUseThePsionGroupAndSavedMachinesResolve() {
        val expected = listOf("psion-3", "acorn-pocket-book", "psion-3a", "acorn-pocket-book-2", "psion-workabout", "psion-3c", "psion-siena",
            Device.PSION_SERIES_5_ID, Device.GEOFOX_ID, "psion-workabout-mx", "psion-3mx", "psion-5mx", "psion-mc218", "psion-revo", Device.OSARIS_ID, "psion-netbook", "psion-5mx-pro", "psion-series7", "psion-revo-plus", "psion-revo-618c",
            "psion-netpad")
        assertEquals(expected, ids("Psion"))
        for (id in expected) assertEquals(id, Device.byId(id)?.id)
    }

    @Test fun sonyEricssonOffersAllThreePhones() {
        val phones = DevicePicker.groups().single { it.first == "Sony Ericsson" }.second
        assertEquals(listOf("sonyericsson-p800", "sonyericsson-p900", "sonyericsson-p910"), phones.map { it.id })
        for (phone in phones) {
            val p910 = phone.id == "sonyericsson-p910"
            assertTrue(phone.hardResetWorks)
            assertTrue(phone.memoryStick)
            assertTrue(phone.runs("speaker"))
            assertTrue(RunningBar.soundKey(phone))
            assertFalse(phone.lowLatencyAudio)
            assertTrue(phone.infrared)
            assertEquals(p910, phone.bluetooth)
            assertNull(phone.reasonFor(Device.INFRARED))
            assertEquals(if (p910) null else "Bluetooth contact beaming is unavailable.", phone.reasonFor(Device.BLUETOOTH))
            val settings = MachineSettings(infrared = "link:peer", bluetooth = "link:peer").forDevice(phone)
            assertEquals("link:peer", settings.infrared)
            assertEquals(if (p910) "link:peer" else BluetoothChoice.OFF, settings.bluetooth)
        }
    }

    @Test fun oldestFirst() {
        assertEquals(listOf("palm-tungsten-t", "palm-zire-71", "palm-tungsten-c", "palm-tungsten-t2", "palm-tungsten-e", "palm-zire-21", "palm-treo-600", "palm-tungsten-t3", "palm-zire-31", "palm-zire-72", "palm-tungsten-t5", "palm-treo650", "palm-e2", "palm-e2-franken", "palm-lifedrive", "palm-tx", "palm-z22", "palm-treo700p", "palm-treo680", "palm-treo755p", "palm-centro"),
            ids("Palm OS 5"))
        assertEquals(listOf("tapwave-zodiac-1", "tapwave-zodiac-2"), ids("Tapwave"))
        assertEquals(
            listOf("sony-clie-s300", "sony-clie-n700c", "sony-clie-n600c", "sony-clie-n710c", "sony-clie-s320", "sony-clie-n610c",
                "sony-clie-n770c", "sony-clie-t415", "sony-clie-t600c", "sony-clie-s360", "sony-clie-t615c", "sony-clie-t625c",
                "sony-clie-nr70v", "sony-clie-nr70", "sony-clie-t650c", "sony-clie-t675c", "sony-clie-sl10", "sony-clie-nx70v", "sony-clie-nx60", "sony-clie-nz90", "sony-clie-sj33",
                "sony-clie-tg50", "sony-clie-sj22", "sony-clie-nx73v", "sony-clie-nx80v", "sony-clie-ux50", "sony-clie-ux40", "sony-clie-tj25", "sony-clie-tj35", "sony-clie-th55", "sony-clie-tj27", "sony-clie-tj37", "sony-clie-vz90"),
            ids("Sony CLIÉ"),
        )
        assertEquals(listOf("alphasmart-dana", "alphasmart-dana-wireless"), ids("AlphaSmart"))
        assertEquals(listOf(Device.COLLIE_ID, Device.A300_ID, "sharp-zaurus-sl-b500", "sharp-zaurus-sl-c700",
            "sharp-zaurus-sl-c750", "sharp-zaurus-sl-c760", "sharp-zaurus-sl-c860",
            Device.ZAURUS_TOSA_ID, Device.ZAURUS_ID, Device.ZAURUS_C1000_ID, "sharp-zaurus-sl-c3100",
            Device.ZAURUS_C3200_ID), ids("Sharp"))
        assertEquals(
            listOf("pilot-1000", "pilot-5000", "pilot-professional", "pilot-personal", "pilot-2mb-upgrade", "pilot-original-2mb-upgrade",
                "palm-iii", "palm-iiix", "palm-v", "palm-vii", "palm-vii-ez", "palm-iiie",
                "palm-vx", "trgpro", "palm-iiixe", "palm-iiic", "palm-m100", "palm-viix",
                "palm-m105", "palm-m500", "handera-330", "palm-m505", "palm-m125", "palm-i705",
                "palm-m515", "palm-m130", "acer-s11", "palm-m520", "palm-tungsten-w", "legend-p168"),
            ids("Palm classic"),
        )
        assertEquals(
            listOf("visor", "visor-deluxe", "visor-solo", "visor-platinum", "visor-prism", "visor-edge", "visor-neo",
                "visor-pro", "treo-180", "treo-180g", "treo-90", "treo-270", "treo-300"),
            ids("Handspring"),
        )
    }
}
