package com.rm.frond

import android.view.KeyEvent
import com.rm.frond.RunningSheets.AudioRow
import com.rm.frond.RunningSheets.ConnRow
import com.rm.frond.RunningSheets.DisplayRow
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.io.RandomAccessFile

class PsionRevoTest {
    @get:Rule val tmp = TemporaryFolder()

    private val revo get() = Device.byId("psion-revo")!!
    private fun key(code: Int, shift: Boolean = false, fn: Boolean = false) = PalmKeys.Key(code, shift, fn)

    // The phone keys revoHostKey (native/BuiltInKeyboardMapping.h) puts on the Revo's matrix.
    private val placed = (KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z) + (KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9) + listOf(
        KeyEvent.KEYCODE_APOSTROPHE, KeyEvent.KEYCODE_COMMA, KeyEvent.KEYCODE_PERIOD, KeyEvent.KEYCODE_SPACE,
        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_TAB, KeyEvent.KEYCODE_DEL,
    )

    @Test fun revoIsListedAsAnEpocDevice() {
        val d = revo
        assertTrue(d.epoc && d.listsPresentOnly && !d.palmOs && !d.runs68k)
        assertEquals("Psion", d.group)
        assertEquals(8L shl 20, d.norSize)
        assertTrue(d.keyboard && d.infrared && d.irPhone && d.serialPort && d.modem && d.sound)
        assertFalse(d.bluetooth || d.usb || d.cardSupported || d.network || d.microphone || d.hasNand)
        assertTrue(DevicePicker.groups().any { (group, devices) -> group == "Psion" && d in devices })
    }

    @Test fun theSheetsModelRowReachesTheSavedSettings() {
        val plus = Device.byId("psion-revo-plus")!!
        val old = MachineSettings()
        val next = old.copy(psionModel = PsionModel.MAKO)
        assertEquals(PsionModel.MAKO, mergeSettingsChange(old, old, next, plus).psionModel)
        assertEquals(PsionModel.REVO_PLUS, mergeSettingsChange(old, old, old, plus).psionModel)
    }

    @Test fun theRevoHasNoRotate() {
        assertFalse(revo.rotates)
        assertFalse(Device.entries.filter { it.epoc }.any { it.rotates })
        assertFalse(Device.entries.filter { it.runs68k }.any { it.rotates })
        assertTrue(Device.TX.rotates)
    }

    @Test fun theRevoKeyboardIsNotThePalmInfraredKeyboard() {
        val d = revo
        assertFalse(d.infraredKeyboard)
        assertTrue(Device.TX.infraredKeyboard)
        val rows = RunningMenu.rows(d, RunningMenu.State())
        val ids = rows.map { it.id }
        assertFalse(RunningMenu.Id.KEYBOARD in ids)
        assertFalse(RunningMenu.Id.MICROPHONE in ids || RunningMenu.Id.NETWORK in ids || RunningMenu.Id.PC_LINK in ids)
        assertTrue(RunningMenu.Id.HARD_RESET in ids && d.hardResetWorks)
        // Beaming doesn't wait on a keyboard state the core never sends for the Revo.
        assertTrue(RunningSheets.beamUsable(d, null))
    }

    @Test fun connectionsAreInfraredAndTheDockSerial() {
        assertEquals(listOf(ConnRow.BEAM, ConnRow.SERIAL), RunningSheets.connectionRows(revo, NetRelay.Phase.OFF, false))
        assertFalse(revo.usbNetwork)
        val serial = InfraredChoice.serialChoices(InfraredChoice.OFF, emptyList(), revo.modem, ppp = revo.runs68k,
            keyboard = revo.serialKeyboard).map { it.first }
        assertEquals(listOf(InfraredChoice.OFF, InfraredChoice.MODEM), serial)
        val ir = InfraredChoice.infraredChoices(InfraredChoice.OFF, emptyList(), revo.irPhone,
            sync = InfraredChoice.offerIrSync(revo, MachineSettings())).map { it.first }
        assertEquals(listOf(InfraredChoice.OFF, InfraredChoice.PHONE, InfraredChoice.PRINTER), ir)
    }

    @Test fun settingsAreTheArmDeviceOnes() {
        val d = revo
        assertEquals(Engine.FAST, d.defaultEngine)
        assertTrue(d.coreDefaultsFast)
        assertEquals(MachineRows(contrast = false, speed = true, engine = true, audioPreview = true), MachineRows.of(d))
        assertEquals(listOf(AudioRow.SOUND, AudioRow.AUDIO_PREVIEW), RunningSheets.audioRows(d))
        assertFalse(d.lowLatencyAudio)
        assertTrue(DisplayRow.SHOW_KEYBOARD in RunningSheets.displayRows(d) && DisplayRow.SPEED in RunningSheets.displayRows(d))
        assertTrue("--hide-keyboard" in MachineSettings(showKeyboard = false).arguments(tg50Controls = d.keyboardChoice))
        assertTrue("keyboard=off" in MachineSettings(showKeyboard = false).displayArgument(tg50Controls = d.keyboardChoice))
        assertEquals("ROM image", d.firmwareLabel)
    }

    @Test fun lettersDigitsAndShiftedSymbolsFollowTheUkLegends() {
        assertEquals(key(KeyEvent.KEYCODE_A), RevoKeys.forChar('a'))
        assertEquals(key(KeyEvent.KEYCODE_Q, shift = true), RevoKeys.forChar('Q'))
        assertEquals(key(KeyEvent.KEYCODE_0), RevoKeys.forChar('0'))
        val shifted = mapOf('!' to KeyEvent.KEYCODE_1, '"' to KeyEvent.KEYCODE_2, '£' to KeyEvent.KEYCODE_3, '$' to KeyEvent.KEYCODE_4,
            '%' to KeyEvent.KEYCODE_5, '^' to KeyEvent.KEYCODE_6, '&' to KeyEvent.KEYCODE_7, '*' to KeyEvent.KEYCODE_8,
            '(' to KeyEvent.KEYCODE_9, ')' to KeyEvent.KEYCODE_0, '@' to KeyEvent.KEYCODE_APOSTROPHE,
            '/' to KeyEvent.KEYCODE_COMMA, '?' to KeyEvent.KEYCODE_PERIOD)
        for ((c, code) in shifted) assertEquals("$c", key(code, shift = true), RevoKeys.forChar(c))
        val fn = mapOf('_' to KeyEvent.KEYCODE_1, '#' to KeyEvent.KEYCODE_2, '\\' to KeyEvent.KEYCODE_3, '~' to KeyEvent.KEYCODE_4,
            '<' to KeyEvent.KEYCODE_5, '>' to KeyEvent.KEYCODE_6, '[' to KeyEvent.KEYCODE_7, ']' to KeyEvent.KEYCODE_8,
            '{' to KeyEvent.KEYCODE_9, '}' to KeyEvent.KEYCODE_0, '€' to KeyEvent.KEYCODE_E, '×' to KeyEvent.KEYCODE_Y,
            '÷' to KeyEvent.KEYCODE_U, '+' to KeyEvent.KEYCODE_I, '-' to KeyEvent.KEYCODE_O, '=' to KeyEvent.KEYCODE_P,
            ';' to KeyEvent.KEYCODE_L, ':' to KeyEvent.KEYCODE_APOSTROPHE)
        for ((c, code) in fn) assertEquals("$c", key(code, fn = true), RevoKeys.forChar(c))
        assertNull(RevoKeys.forChar('|'))
        assertNull(RevoKeys.forChar('`'))
    }

    @Test fun imeTextLandsOnlyOnKeysTheMatrixHas() {
        val text = "Hello, World! \"£5\" a-b=c; x:y @home/3?\n\t{[<_>]} €×÷+~#\\%^&*()'’“”"
        val keys = RevoKeys.forText(text)
        assertEquals(text.length, keys.size)
        for (k in keys) assertTrue("${k.code}", k.code in placed)
        assertFalse(keys.any { it.shift && it.fn })
        assertEquals(listOf(key(KeyEvent.KEYCODE_H, shift = true), key(KeyEvent.KEYCODE_I)), RevoKeys.forText("Hi"))
        // The soft keyboard's edits backspace with the Revo's Del key.
        assertEquals(key(KeyEvent.KEYCODE_DEL), RevoKeys.forChar('\b'))
    }

    @Test fun phoneKeysWithoutARevoKeyTypeTheirCharacter() {
        assertEquals(key(KeyEvent.KEYCODE_O, fn = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_MINUS, 0, '-'.code))
        assertEquals(key(KeyEvent.KEYCODE_COMMA, shift = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_SLASH, 0, '/'.code))
        assertEquals(key(KeyEvent.KEYCODE_5), RevoKeys.hardwareKey(KeyEvent.KEYCODE_NUMPAD_5, 0, '5'.code))
        // Shifted and other keys the Revo lacks type their character, with the phone's Shift let go.
        val shift = KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON
        assertEquals(key(KeyEvent.KEYCODE_I, fn = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_EQUALS, shift, '+'.code))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE, fn = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_SEMICOLON, shift, ':'.code))
        assertEquals(key(KeyEvent.KEYCODE_1, fn = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_MINUS, shift, '_'.code))
        for ((code, c) in listOf(KeyEvent.KEYCODE_GRAVE to '~', KeyEvent.KEYCODE_AT to '@', KeyEvent.KEYCODE_POUND to '#',
                KeyEvent.KEYCODE_STAR to '*', KeyEvent.KEYCODE_PLUS to '+'))
            assertEquals("$c", RevoKeys.forChar(c), RevoKeys.hardwareKey(code, 0, c.code))
        assertEquals(listOf(KeyEvent.KEYCODE_SHIFT_LEFT), RevoKeys.heldModifiers(shift))
        assertEquals(listOf(KeyEvent.KEYCODE_SHIFT_RIGHT, KeyEvent.KEYCODE_ALT_LEFT),
            RevoKeys.heldModifiers(KeyEvent.META_SHIFT_RIGHT_ON or KeyEvent.META_ALT_LEFT_ON or KeyEvent.META_ALT_ON))
        assertEquals(emptyList<Int>(), RevoKeys.heldModifiers(0))
        // Ctrl, keys without a character or a Revo one, and keys the core maps itself are left to SDL.
        assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_BACK, 0, 0))
        assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_GRAVE, 0, 'é'.code))
        assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_MINUS, KeyEvent.META_CTRL_ON, '-'.code))
        assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_A, 0, 'a'.code))
        assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_2, 0, '2'.code))
        for (code in placed) assertNull(RevoKeys.hardwareKey(code, 0, 'x'.code))
    }

    @Test fun imeReplacementsBackspaceOnlyOverTypedCharacters() {
        // é has no Revo key, so only "ab" was typed and only that is taken back.
        assertEquals(PalmKeys.Edit(2, "x"), PalmKeys.edit("abé", "x", RevoKeys::forText))
        assertEquals(PalmKeys.Edit(1, "d"), PalmKeys.edit("abc", "abd", RevoKeys::forText))
        assertEquals(PalmKeys.Edit(0, "e"), PalmKeys.edit("é", "e"))
    }

    @Test fun modemSyncIsOnlySentWhereTheCoreHasIt() {
        assertNull(modemSyncMode(InfraredChoice.OFF, InfraredChoice.MODEM, false))
        assertNull(modemSyncMode(InfraredChoice.MODEM, InfraredChoice.OFF, false))
        assertEquals("off", modemSyncMode(InfraredChoice.OFF, InfraredChoice.MODEM, true))
        assertEquals("sync", modemSyncMode(InfraredChoice.MODEM, InfraredChoice.OFF, true))
        assertNull(modemSyncMode(InfraredChoice.OFF, InfraredChoice.OFF, true))
    }

    private fun le32(file: RandomAccessFile, at: Long, value: Long) {
        file.seek(at)
        file.write(byteArrayOf(value.toByte(), (value shr 8).toByte(), (value shr 16).toByte(), (value shr 24).toByte()))
    }

    private fun epocRom(size: Long, sizeWord: Long = size): File {
        val f = tmp.newFile()
        RandomAccessFile(f, "rw").use { file ->
            file.setLength(size)
            le32(file, 0, 0xea00003eL)
            le32(file, 4, 0xea0003ccL)
            if (size == 16L shl 20) le32(file, 0x80, 0x000e0801L)
            le32(file, 0x8c, 0x50000000L)
            le32(file, 0x90, sizeWord)
        }
        return f
    }

    @Test fun epocRomsAreDetectedAndKeptToTheRevo() {
        val plus = Device.byId("psion-revo-plus")!!
        val r618c = Device.byId("psion-revo-618c")!!
        val rom = epocRom(8L shl 20)
        assertEquals(Firmware.EpocRom.REVO, Firmware.epocRom(rom))
        assertEquals(revo, Firmware.detect(rom))
        assertNull(Firmware.check(revo, rom, null))
        assertNull(Firmware.check(plus, rom, null))
        val eight = "This is a Psion Revo ROM image. Choose Psion Revo or Psion Revo Plus."
        assertEquals(eight, Firmware.check(Device.TX, rom, null))
        assertEquals(eight, Firmware.check(Device.byId("palm-iiix")!!, rom, null))
        assertEquals(eight, Firmware.check(r618c, rom, null))
        assertEquals("The Psion Revo has no NAND. Leave the NAND image empty.", Firmware.check(revo, rom, tmp.newFile()))
        val big = epocRom(16L shl 20)
        assertEquals(Firmware.EpocRom.SIXTEEN, Firmware.epocRom(big))
        assertEquals(r618c, Firmware.detect(big))
        assertNull(Firmware.check(r618c, big, null))
        val mx = epocRom(16L shl 20)
        RandomAccessFile(mx, "rw").use {
            le32(it, 0x80, 0x01040501L)
            le32(it, 0x84, 0xbde61000L)
        }
        assertEquals(Firmware.EpocRom.SERIES_5MX, Firmware.epocRom(mx))
        val series5mx = Device.byId(Device.PSION_5MX_ID)!!
        assertEquals(series5mx, Firmware.detect(mx))
        assertNull(Firmware.check(series5mx, mx, null))
        assertEquals("This is a Psion Series 5mx ROM image. Choose Psion Series 5mx.", Firmware.check(r618c, mx, null))
        // The OEM build 254 holds only its used ROM, with the 16 MiB logical ROM in its header.
        val oem = epocRom(0x98e000L, 16L shl 20)
        assertEquals(Firmware.EpocRom.NONE, Firmware.epocRom(oem))
        RandomAccessFile(oem, "rw").use {
            le32(it, 0x80, 0x00fe0501L)
            le32(it, 0x84, 0x5f691000L)
        }
        assertEquals(Firmware.EpocRom.SERIES_5MX, Firmware.epocRom(oem))
        assertEquals(series5mx, Firmware.detect(oem))
        assertNull(Firmware.check(series5mx, oem, null))
        assertEquals("This is a Psion Series 5mx ROM image. Choose Psion Series 5mx.", Firmware.check(revo, oem, null))
        RandomAccessFile(oem, "rw").use { le32(it, 0x90, 0x98e000L) }
        assertEquals(Firmware.EpocRom.NONE, Firmware.epocRom(oem))
        val padded = epocRom(16L shl 20)
        RandomAccessFile(padded, "rw").use {
            le32(it, 0x80, 0x00fe0501L)
            le32(it, 0x84, 0x5f691000L)
        }
        assertEquals(Firmware.EpocRom.SERIES_5MX, Firmware.epocRom(padded))
        val sixteen = "This is a Psion Revo 618c ROM image. Choose Psion Revo 618c."
        for (d in listOf(revo, plus, Device.TX)) assertEquals(sixteen, Firmware.check(d, big, null))
        for (bad in listOf(epocRom(8L shl 20, 16L shl 20), epocRom(4L shl 20), tmp.newFile().apply { writeBytes(ByteArray(8 shl 20)) })) {
            assertEquals(Firmware.EpocRom.NONE, Firmware.epocRom(bad))
            assertEquals("This file isn't a Psion Revo ROM image. Choose another file.", Firmware.check(revo, bad, null))
        }
        for (d in listOf(plus, r618c)) assertTrue(d.epoc && d.group == "Psion" && d.keyboardChoice && !d.infraredKeyboard)
    }

    @Test fun series5FirmwareMatchesThePickerAndRejectsAnUnknownEarlyDump() {
        val series5 = Device.byId(Device.PSION_SERIES_5_ID)!!
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use {
            it.setLength(6L shl 20)
            le32(it, 0, 0xea00003eL)
            le32(it, 0x80, 0x00910101L)
            le32(it, 0x8c, 0x50000000L)
            le32(it, 0x90, 6L shl 20)
            le32(it, 0x94, 0x504138a0L)
            le32(it, 0x98, 0x80100000L)
            le32(it, 0x9c, 0x80000000L)
            it.seek(0x7bab8)
            it.writeBytes("SERIES5 R1")
        }
        assertEquals(Firmware.EpocRom.SERIES_5, Firmware.epocRom(rom))
        assertEquals(series5, Firmware.detect(rom))
        assertNull(Firmware.check(series5, rom, null))
        val wrongDevice = "This is a Psion Series 5 ROM image. Choose Psion Series 5."
        assertEquals(wrongDevice, Firmware.check(revo, rom, null))
        assertEquals(wrongDevice, Firmware.check(Device.TX, rom, null))
        RandomAccessFile(rom, "rw").use {
            le32(it, 0x80, 0x00710001L)
            le32(it, 0x53e1c, 0xe51ff004L)
            le32(it, 0x53e20, 0xffd002a8L)
            it.seek(0x7a454)
            it.writeBytes("SERIES5 R1")
        }
        assertNull(Firmware.detect(rom))
        assertEquals("This Series 5 build 113 dump can't start. Its loader code is damaged and Frond only repairs the supported dump.", Firmware.check(series5, rom, null))
        // The setting doesn't help: the dump can't start, so the message stays.
        val on113 = Firmware.Unsupported(true)
        assertEquals("This Series 5 build 113 dump can't start. Its loader code is damaged and Frond only repairs the supported dump.",
            Firmware.check(series5, rom, null, true, on113))
        assertFalse(on113.used)
        System.getenv("FROND_TEST_SERIES5_BUILD113")?.let { source ->
            val known = java.io.File(source)
            assertEquals(Firmware.EpocRom.SERIES_5_EARLY_REPAIRED, Firmware.epocRom(known))
            assertEquals(series5, Firmware.detect(known))
            assertNull(Firmware.check(series5, known, null))
            assertEquals(wrongDevice, Firmware.check(revo, known, null))
        }
    }

    @Test fun geofoxFirmwareMatchesThePicker() {
        val geofox = Device.byId(Device.GEOFOX_ID)!!
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use {
            it.setLength(8L shl 20)
            le32(it, 0, 0xea00003eL)
            le32(it, 0x80, 0x00920101L)
            le32(it, 0x84, 0x2fc43000L)
            le32(it, 0x8c, 0x50000000L)
            le32(it, 0x90, 8L shl 20)
            le32(it, 0x94, 0x50001010L)
            le32(it, 0x98, 0x80100000L)
            le32(it, 0x9c, 0x80000000L)
        }
        assertEquals(geofox, Firmware.detect(rom))
        assertNull(Firmware.check(geofox, rom, null))
        assertTrue(geofox.compactFlash && geofox.screenOnlyChoice && geofox.microphone)
        assertEquals("This is a Geofox One ROM image. Choose Geofox One.", Firmware.check(revo, rom, null))
        RandomAccessFile(rom, "rw").use { le32(it, 0xcc, 1L) }
        assertNull(Firmware.detect(rom))
    }

    @Test fun osarisFirmwareMatchesThePickerAndChecksTheVariant() {
        val osaris = Device.byId(Device.OSARIS_ID)!!
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use {
            it.setLength(8L shl 20)
            le32(it, 0, 0xea00003eL)
            le32(it, 0x80, 0x00d10201L)
            le32(it, 0x84, 0xfe692c00L)
            le32(it, 0x8c, 0x50000000L)
            le32(it, 0x90, 8L shl 20)
            le32(it, 0x94, 0x50000ca0L)
            le32(it, 0x98, 0x80000000L)
            le32(it, 0xcc, 0x50001710L)
        }
        assertEquals(osaris, Firmware.detect(rom))
        assertNull(Firmware.check(osaris, rom, null))
        assertTrue(osaris.compactFlash && osaris.screenOnlyChoice && !osaris.psionWithRecorder)
        assertEquals("This is an Oregon Osaris ROM image. Choose Oregon Osaris.", Firmware.check(revo, rom, null))
        RandomAccessFile(rom, "rw").use { le32(it, 0xcc, 0x51001710L) }
        assertNull(Firmware.detect(rom))
    }

    @Test fun mc218FirmwareRecognisesOnlyTheStockEnglishHeader() {
        val mc218 = Device.byId(Device.PSION_MC218_ID)!!
        val rom = epocRom(12L shl 20, 16L shl 20)
        RandomAccessFile(rom, "rw").use {
            le32(it, 0x80, 0x01030501L)
            le32(it, 0x84, 0xba96d000L)
        }
        assertEquals(Firmware.EpocRom.MC218, Firmware.epocRom(rom))
        assertEquals(mc218, Firmware.detect(rom))
        assertNull(Firmware.check(mc218, rom, null))
        assertEquals("This is an Ericsson MC218 ROM image. Choose Ericsson MC218.", Firmware.check(revo, rom, null))
        assertEquals(Engine.FAST, mc218.defaultEngine)
        assertEquals(RevoKeys.Layout.MC218, RevoKeys.layout(mc218, PsionModel.REVO_PLUS))
        RandomAccessFile(rom, "rw").use {
            le32(it, 0x80, 0x01000501L)
            le32(it, 0x84, 0x5f691000L)
        }
        assertEquals(Firmware.EpocRom.NONE, Firmware.epocRom(rom))
    }

    @Test fun fiveMxProRecognisesV109ButRefusesAnAlteredBootFlash() {
        val pro = Device.byId(Device.PSION_5MX_PRO_ID)!!
        val flash = tmp.newFile()
        RandomAccessFile(flash, "rw").use {
            it.setLength(pro.norSize)
            le32(it, 0, 0xea000006L)
            le32(it, 4, 0xea000006L)
            le32(it, 0x18, 0xea00199bL)
            le32(it, 0x278, 0xeb0033edL)
        }
        assertEquals(Firmware.EpocRom.SERIES_5MX_PRO, Firmware.epocRom(flash))
        assertEquals(pro, Firmware.detect(flash))
        assertEquals("This bootloader is for the Psion Series 5mx Pro. Choose Psion Series 5mx Pro.", Firmware.check(revo, flash, null))
        assertEquals("Choose the Series 5mx Pro v1.09 bootloader.", Firmware.check(pro, flash, null))
        assertEquals("Choose the Series 5mx Pro v1.09 bootloader.", Firmware.check(pro, flash, null, true, Firmware.Unsupported(true)))
        // Another Psion refuses the bootloader with the setting on too: it isn't a ROM.
        assertNotNull(Firmware.check(revo, flash, null, true, Firmware.Unsupported(true)))
        assertEquals(RevoKeys.Layout.GERMAN, RevoKeys.layout(pro, PsionModel.REVO_PLUS))
        RandomAccessFile(flash, "rw").use { le32(it, 0x278, 0xeb0033ebL) }
        assertEquals(Firmware.EpocRom.NONE, Firmware.epocRom(flash))
    }

    // The Revo Plus's Model: Revo Plus (UK) or Diamond Mako (US), saved with the machine and passed to the core.
    @Test fun revoPlusModelIsSavedAndPassed() {
        val plus = Device.byId("psion-revo-plus")!!
        val defaults = MachineSettings.defaults(plus)
        assertEquals(PsionModel.REVO_PLUS, defaults.psionModel)
        assertEquals(listOf("--psion-model", "revo-plus"), defaults.psionModelArguments(plus))
        val mako = defaults.copy(psionModel = PsionModel.MAKO)
        assertEquals(listOf("--psion-model", "mako"), mako.psionModelArguments(plus))
        for (other in listOf(revo, Device.byId("psion-revo-618c")!!, Device.TX)) assertEquals(emptyList<String>(), mako.psionModelArguments(other))
        assertEquals(PsionModel.MAKO, MachineSettings.from(mako.json()).psionModel)
        assertFalse(defaults.json().has("psionModel"))
        assertEquals(PsionModel.REVO_PLUS, MachineSettings.from(defaults.json()).psionModel)
    }

    // The US keyboard (the Mako and the 618c) as EPOC's EkData2 types it.
    @Test fun usKeyboardTypesTheUsLegends() {
        val plus = Device.byId("psion-revo-plus")!!
        assertTrue(RevoKeys.usKeyboard(plus, PsionModel.MAKO))
        assertFalse(RevoKeys.usKeyboard(plus, PsionModel.REVO_PLUS))
        assertTrue(RevoKeys.usKeyboard(Device.byId("psion-revo-618c")!!, PsionModel.REVO_PLUS))
        assertFalse(RevoKeys.usKeyboard(revo, PsionModel.MAKO))
        "!@#$%^&*()".forEachIndexed { i, c ->
            assertEquals("$c", key(if (i == 9) KeyEvent.KEYCODE_0 else KeyEvent.KEYCODE_1 + i, shift = true), RevoKeys.forChar(c, us = true))
        }
        assertEquals(key(KeyEvent.KEYCODE_2, fn = true), RevoKeys.forChar('~', us = true))
        assertEquals(key(KeyEvent.KEYCODE_3, fn = true), RevoKeys.forChar('\\', us = true))
        assertEquals(key(KeyEvent.KEYCODE_4, fn = true), RevoKeys.forChar('/', us = true))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE), RevoKeys.forChar(':', us = true))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE, shift = true), RevoKeys.forChar('"', us = true))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE, fn = true), RevoKeys.forChar(';', us = true))
        assertEquals(key(KeyEvent.KEYCODE_COMMA, shift = true), RevoKeys.forChar('?', us = true))
        assertEquals(key(KeyEvent.KEYCODE_PERIOD, shift = true), RevoKeys.forChar('\'', us = true))
        assertEquals(key(KeyEvent.KEYCODE_PERIOD, shift = true), RevoKeys.forChar('’', us = true))
        assertEquals(key(KeyEvent.KEYCODE_L, fn = true), RevoKeys.forChar('|', us = true))
        assertNull(RevoKeys.forChar('£', us = true))
        assertNull(RevoKeys.forChar('|'))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE, shift = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_SEMICOLON, KeyEvent.META_SHIFT_ON, '"'.code, us = true))
    }

    // On the US models the phone's ' , . keys type their own characters; on the UK Revo they stay by position.
    @Test fun usModelsTypeThePhonesQuoteCommaAndFullStop() {
        val shift = KeyEvent.META_SHIFT_ON
        assertEquals(key(KeyEvent.KEYCODE_PERIOD, shift = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_APOSTROPHE, 0, '\''.code, us = true))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE, shift = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_APOSTROPHE, shift, '"'.code, us = true))
        assertEquals(key(KeyEvent.KEYCODE_COMMA), RevoKeys.hardwareKey(KeyEvent.KEYCODE_COMMA, 0, ','.code, us = true))
        assertEquals(key(KeyEvent.KEYCODE_5, fn = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_COMMA, shift, '<'.code, us = true))
        assertEquals(key(KeyEvent.KEYCODE_PERIOD), RevoKeys.hardwareKey(KeyEvent.KEYCODE_PERIOD, 0, '.'.code, us = true))
        assertEquals(key(KeyEvent.KEYCODE_6, fn = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_PERIOD, shift, '>'.code, us = true))
        for (code in listOf(KeyEvent.KEYCODE_APOSTROPHE, KeyEvent.KEYCODE_COMMA, KeyEvent.KEYCODE_PERIOD)) {
            assertNull(RevoKeys.hardwareKey(code, 0, 'x'.code))
            assertNull(RevoKeys.hardwareKey(code, shift, '?'.code))
        }
        assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_A, 0, 'a'.code, us = true))
    }

    private class Folder(val files: MutableMap<String, ByteArray> = sortedMapOf(), val folders: MutableMap<String, Folder> = sortedMapOf(),
                         val failOn: String? = null) : CardFiles.HostFolder {
        override fun folder(name: String) = Folder(failOn = failOn).also { folders[name] = it }
        override fun file(name: String): OutputStream = if (name == failOn) throw IOException("full") else object : ByteArrayOutputStream() {
            override fun close() { files[name] = toByteArray() }
        }
    }

    private class Node(override val name: String, val bytes: ByteArray? = null, val kids: List<Node> = emptyList()) : FolderCard.Node {
        override val isDirectory get() = bytes == null
        override val size get() = bytes?.size?.toLong() ?: 0L
        override fun children() = kids
        override fun open(): InputStream = bytes!!.inputStream()
    }

    @Test fun backupFoldersCopyBothWays() {
        val staged = tmp.newFolder("staged")
        File(staged, "backup.txt").writeText("frond-psion-backup 1 C\n")
        File(staged, "C/System").mkdirs()
        File(staged, "C/System/System.ini").writeBytes(byteArrayOf(1, 2, 3))
        File(staged, "C/Documents").mkdirs()
        val out = Folder()
        assertEquals(2, PsionFiles.copyOut(staged, out))
        assertEquals("frond-psion-backup 1 C\n", String(out.files.getValue("backup.txt")))
        assertTrue(out.folders.getValue("C").folders.getValue("Documents").files.isEmpty())
        assertEquals(listOf<Byte>(1, 2, 3), out.folders.getValue("C").folders.getValue("System").files.getValue("System.ini").toList())

        // A copy that fails partway leaves no backup.txt behind, so Restore won't take the folder.
        val partial = Folder(failOn = "System.ini")
        assertTrue(runCatching { PsionFiles.copyOut(staged, partial) }.isFailure)
        assertFalse("backup.txt" in partial.files)

        val picked = Node("Revo backup", kids = listOf(Node("backup.txt", "list".toByteArray()),
            Node("C", kids = listOf(Node("System", kids = listOf(Node("System.ini", byteArrayOf(9))))))))
        val back = tmp.newFolder("back")
        PsionFiles.copyIn(picked, back)
        assertEquals("list", File(back, "backup.txt").readText())
        assertEquals(listOf<Byte>(9), File(back, "C/System/System.ini").readBytes().toList())

        for (name in listOf("..", ".", "", "a/b")) {
            val into = tmp.newFolder()
            val failed = runCatching { PsionFiles.copyIn(Node("top", kids = listOf(Node(name, byteArrayOf(1)))), into) }
            assertTrue(name, failed.isFailure)
            assertTrue(into.list()!!.isEmpty())
        }
    }

    @Test fun backupFolderNamesAreFileSafe() {
        assertEquals("Psion Revo backup 20261128-101500", RunningSheets.psionBackupName("Psion Revo", "20261128-101500"))
        assertEquals("a_b backup 1", RunningSheets.psionBackupName("a/b", "1"))
        assertEquals("Psion backup 1", RunningSheets.psionBackupName(" ", "1"))
    }
}
