package com.rm.frond

import android.view.KeyEvent
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.RandomAccessFile

class PsionProImagesTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun setupRestoresItsInputAndCopiesItOnlyUntilTheFirstSave() {
        val dir = tmp.newFolder()
        val pick = PsionProImages.Pick(PsionProImages.Source.BOOT_CARD, "content://test/boot")
        assertEquals(pick, PsionProImages.Pick.from(JSONObject(pick.putInto(JSONObject()).toString())))
        assertTrue(PsionProImages.arguments(dir).isEmpty())
        val boot = File(dir, pick.source.file).apply { writeBytes(ByteArray(512)) }
        assertEquals(listOf("--cf", boot.path), PsionProImages.arguments(dir))
        assertFalse(packableName(boot.name))
        val duplicate = File(tmp.root, "duplicate")
        assertNull(copyMachine(dir, duplicate, Long.MAX_VALUE, copyCard = false))
        assertTrue(boot.readBytes().contentEquals(File(duplicate, boot.name).readBytes()))
        val os = File(dir, PsionProImages.Source.OS_IMAGE.file).apply { writeText("os") }
        assertTrue(PsionProImages.arguments(dir).isEmpty())
        boot.delete()
        assertEquals(listOf("--psion-os", os.path), PsionProImages.arguments(dir))
        File(dir, "session.frond").writeText("save")
        val afterSave = File(tmp.root, "afterSave")
        assertNull(copyMachine(dir, afterSave, Long.MAX_VALUE))
        assertFalse(File(afterSave, os.name).exists())
        PsionProImages.discard(dir)
        assertFalse(os.exists())
    }

    @Test fun setupRejectsWrongOsAndWrappedOrMisalignedCards() {
        val file = tmp.newFile()
        RandomAccessFile(file, "rw").use { it.setLength(psionProGermanOs.bytes) }
        assertNotNull(PsionProImages.imageError(PsionProImages.Source.OS_IMAGE, file))
        file.writeBytes(ByteArray(511))
        assertNotNull(PsionProImages.imageError(PsionProImages.Source.BOOT_CARD, file))
        file.writeBytes("FRONDCF".toByteArray().copyOf(512))
        assertNotNull(PsionProImages.imageError(PsionProImages.Source.BOOT_CARD, file))
        file.writeBytes(ByteArray(512))
        assertNull(PsionProImages.imageError(PsionProImages.Source.BOOT_CARD, file))
    }

    @Test fun psionControllerUsesTheArrowEnterPowerAndRecorderKeys() {
        val devices = Device.shown.filter { it.psionWithRecorder }
        assertEquals(setOf(Device.PSION_SERIES_5_ID, Device.PSION_5MX_ID, Device.PSION_MC218_ID,
            Device.PSION_5MX_PRO_ID), devices.map { it.id }.toSet())
        for (device in devices) {
            assertEquals(PalmButton.PSION_ENTER, ControllerMap.defaults(device).keys[KeyEvent.KEYCODE_BUTTON_A])
            assertEquals(PalmButton.POWER, ControllerMap.defaults(device).keys[KeyEvent.KEYCODE_BUTTON_MODE])
            assertEquals(PalmButton.UP, ControllerMap.defaults(device).keys[KeyEvent.KEYCODE_DPAD_UP])
            assertEquals(listOf("psion-record", "psion-play", "psion-stop"), PalmButton.listed(device).takeLast(3).map { it.id })
            val custom = ControllerMap.decode("99:psion-record,100:psion-play,101:psion-stop", device)
            assertEquals(listOf(PalmButton.PSION_RECORD, PalmButton.PSION_PLAY, PalmButton.PSION_STOP), custom.keys.values.toList())
            assertEquals(listOf(0x40000049, 0x4000004a, 0x4000004b), custom.keys.values.map { PalmButtons.sdlKey(it, device) })
        }
        assertFalse(PalmButton.PSION_RECORD in PalmButton.listed(Device.byId("psion-revo")!!))
    }
}
