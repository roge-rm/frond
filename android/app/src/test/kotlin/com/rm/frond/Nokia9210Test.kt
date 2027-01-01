package com.rm.frond

import java.io.RandomAccessFile
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class Nokia9210Test {
    @get:Rule val temp = TemporaryFolder()
    private val models = listOf("nokia-9210", "nokia-9210i").map { checkNotNull(Device.byId(it)) }

    @Test fun packedNorMustMatchTheModel() {
        for (device in models) {
            val size = (if (device.id == "nokia-9210") 12L else 16L) shl 20
            assertEquals(size, Firmware.pickLimit(device))
            val image = temp.newFile()
            RandomAccessFile(image, "rw").use { file ->
                file.setLength(size)
                file.seek(3)
                file.write(0xea)
                assertNotNull(Firmware.check(device, image, null, anyFirmware = true))
                file.seek(size - 0x30000)
                file.writeBytes("\u0000MPPV ")
                assertEquals(device, Firmware.detect(image))
                assertNull(Firmware.check(device, image, null))
                assertNotNull(Firmware.check(device, image, temp.newFile()))
                assertNotNull(Firmware.check(models.single { it != device }, image, null, anyFirmware = true))
                file.seek(3)
                file.write(0)
                assertNotNull(Firmware.check(device, image, null))
            }
        }
    }

    @Test fun exactByDefaultAndSavedFastStillLaunches() {
        for (device in models) {
            assertFalse(device.coreDefaultsFast)
            assertTrue(device.engineChoice)
            val defaults = MachineSettings.defaults(device)
            assertEquals(Engine.EXACT, defaults.engine)
            val saved = defaults.copy(engine = Engine.FAST).json()
            val loaded = MachineSettings.from(saved, defaults).forDevice(device)
            assertEquals(Engine.FAST, loaded.engine)
            val args = loaded.arguments()
            assertTrue("--engine" in args)
            assertEquals("fast", args[args.indexOf("--engine") + 1])
        }
    }

    @Test fun communicatorControlsAndPorts() {
        for (device in models) {
            assertTrue(device in Device.shown)
            assertEquals(listOf("--device", device.id), device.coreFlags)
            assertTrue(device.folds && device.turnsScreen)
            assertEquals("fold", device.lidCommand)
            assertTrue(device.runs(Device.LID))
            assertEquals("serial-mode", ConnectionRoute.mode(device, Device.SERIAL, "link:wired"))
            assertEquals("irda-mode", ConnectionRoute.mode(device, Device.INFRARED, "link:ir"))
            assertNull(ConnectionRoute.mode(device, Device.SERIAL, "host:/private/tty"))
            assertNull(SyncProtocol.forDevice(device))
            assertFalse(device.splitFirmware || device.phoneRadio || device.infraredPrinter || device.serialPrinter)
            assertFalse(device.usb || device.bluetooth || device.camera || device.networkSupported)
            assertEquals("MMC", device.cardLabel)
            assertTrue(CardChoices.fits(device, "mmc", 1024))
            assertFalse(CardChoices.fits(device, "mmc", 2048))
            assertFalse(CardChoices.deviceTakesKind(device, "sd"))
            assertTrue(device.storageSlots.single().families.single().accepts(1024L shl 20))
        }
    }
}
