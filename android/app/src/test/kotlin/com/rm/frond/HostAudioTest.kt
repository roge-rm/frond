package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class HostAudioTest {
    @Test fun profilesAndSavedChoices() {
        assertEquals(4, HostAudio.speakerphone())
        val saved = MachineSettings.from(MachineSettings(fastAudio = true).json())
        assertTrue(saved.fastAudio)
        val phones = mutableSetOf<String>()
        for (d in Device.entries) {
            val id = d.id
            assertEquals(id, d.sound, d.hostAudio.speaker)
            assertEquals(id, d.microphone, d.hostAudio.microphone)
            val supported = d.sound && !d.runs68k && !d.zodiac && d.cohort != "clie-tj" && !d.tungstenSlider &&
                !d.palmOmap31x && d.os != "magic-cap" && !d.epoc && !d.sibo && !d.nandBoot && !d.hp360lx &&
                !d.deviceEmulator && !d.rita && !d.folds && !d.nokiaGeos
            assertEquals(id, supported, d.lowLatencyAudio)
            val shown = !d.listsPresentOnly && !d.zodiac && d.cohort != "clie-tj" &&
                !d.tungstenSlider && !d.palmOmap31x && id != "palm-z22"
            assertEquals(id, shown, MachineRows.of(d).audioPreview)
            val boardJack = id in setOf("palm-tx", "palm-e2", "palm-e2-franken", "palm-zire-72",
                "palm-tungsten-c", "palm-tungsten-t3") || d.a300 || d.zaurus || d.collie || id == "palm-zire-31" ||
                d.treo650 || d.treoSdUpdater || d.centro || d.palmUpdater || d.h4350 || d.ipaq210 ||
                d.rx5915 || d.jornada720
            val codecJack = (d.clieHhe || d.cohort == "clie-tj" || d.clieNx || d.aximX51v || d.maemo ||
                id == "apple-emate300" || d.palmOmap31x) && d.runs(Device.HEADPHONES)
            assertEquals(id, boardJack || codecJack, d.headphonesSupported)
            if (d.nokiaE90) {
                assertFalse(id, d.hostAudio.speaker)
                assertFalse(id, d.hostAudio.microphone)
            } else if (d.rita || d.folds) {
                phones += id
                assertTrue(id, d.hostAudio.speaker && d.hostAudio.microphone)
                assertFalse(id, d.headphonesSupported)
                assertFalse(id, d.lowLatencyAudio)
                assertTrue(id, MachineRows.of(d).audioPreview)
            }
            val jack = when {
                !d.headphonesSupported -> ""
                d.zaurus -> "headphones-preference"
                else -> "headphones"
            }
            assertEquals(id, jack, HostAudio.jack(id))
            for (qualified in listOf(false, true)) {
                val preview = if (qualified) "--fast-audio" else "--low-latency-queue"
                val period = listOf("--audio-period", "1024")
                assertEquals(id, if (supported) listOf(preview) + period else period,
                    saved.audioArguments(d.lowLatencyAudio, 1024) { qualified })
            }
        }
        assertEquals(setOf("sonyericsson-p800", "sonyericsson-p900", "sonyericsson-p910",
            "nokia-9210", "nokia-9210i", "nokia-9300", "nokia-9300i", "nokia-9500"), phones)
    }

    @Test fun lossReplacesAnArmedOrPendingMicrophone() {
        for (previous in listOf("on", "pending")) {
            val state = HostAudio.captureEvent(previous, "off Capture device disconnected")
            assertEquals("off Capture device disconnected", state)
            assertEquals("Capture device disconnected", RunningMenu.microphoneValue(state))
        }
    }

    @Test fun permissionAndActivityMustStillMatch() {
        assertTrue(HostAudio.mayArm(true, true, 7, 7))
        assertFalse(HostAudio.mayArm(true, false, 7, 7))
        assertFalse(HostAudio.mayArm(false, true, 7, 7))
        assertFalse(HostAudio.mayArm(true, true, 8, 7))
    }
}
