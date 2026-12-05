package com.rm.frond

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.os.Bundle
import org.json.JSONObject
import java.io.File

// Runs against Android's real preferences, session files and HomeModel without starting a guest.
class MachineSettingsInstrumentation : Instrumentation() {
    private var inputServer = false
    private lateinit var home: HomeActivity
    private val created = mutableListOf<Session>()
    private var passed = 0
    private val failures = mutableListOf<String>()

    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        inputServer = arguments?.getString("inputServer") == "true"
        start()
    }

    private fun <T> ui(work: () -> T): T {
        var result: Result<T>? = null
        runOnMainSync { result = runCatching(work) }
        return result!!.getOrThrow()
    }

    private val tests = mutableListOf<Pair<String, () -> Unit>>()

    private fun test(name: String, work: () -> Unit) {
        tests += name to work
    }

    // Reports each test with the status keys and codes AndroidJUnitRunner uses (1 start, 0 pass, -2 fail), so
    // connectedDebugAndroidTest counts them.
    private fun runTests() = tests.forEachIndexed { index, (name, work) ->
        fun status(stream: String? = null, stack: String? = null) = Bundle().apply {
            putString("class", this@MachineSettingsInstrumentation.javaClass.name)
            putString("test", name)
            putInt("numtests", tests.size)
            putInt("current", index + 1)
            stream?.let { putString("stream", it) }
            stack?.let { putString("stack", it) }
        }
        sendStatus(1, status())
        try {
            work()
            passed++
            sendStatus(0, status("PASS $name\n"))
        } catch (e: Throwable) {
            failures += "$name: ${e.stackTraceToString()}"
            sendStatus(-2, status("FAIL ${failures.last()}\n", e.stackTraceToString()))
        }
    }

    private fun create(settings: MachineSettings = MachineSettings(), device: Device = Device.TX): Session =
        Sessions.create(targetContext, device, name = "S2 boundary ${created.size}", settings = settings).also { created += it }

    private fun newModel() = ui { HomeModel(home).also { it.reload() } }

    private fun read(session: Session) = checkNotNull(Sessions.read(targetContext, session.id))

    override fun onStart() {
        if (inputServer) { InputAcceptance(this).run(); return }
        val preferences = targetContext.getSharedPreferences("settings", 0)
        val original = preferences.all.toMap()
        try {
            home = startActivitySync(Intent(targetContext, HomeActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as HomeActivity
            val expected = MachineSettings(ScreenSize.WHOLE, smoothing = true, sound = false, fastAudio = true)
            test("legacy SharedPreferences migrate once into durable session metadata") {
                preferences.edit().clear().putString("size", "WHOLE").putBoolean("smoothing", true)
                    .putBoolean("sound", false).putBoolean("fastAudio", true).commit()
                val legacy = MachineSettings.from(Settings.legacyMachine(targetContext, Device.TX).json())
                check(legacy.size == ScreenSize.WHOLE && legacy.smoothing && !legacy.sound)
                // Sessions.read gives a migrated machine its device's default engine.
                val migrated = legacy.copy(engine = Device.TX.defaultEngine)
                val session = create()
                val sidecar = File(session.folder, "${session.id}.json")
                val json = JSONObject(sidecar.readText()).apply { remove("settings") }
                sidecar.writeText(json.toString())
                check(read(session).settings == migrated)
                check(preferences.getBoolean("fastAudio.palm-tx", false))
                preferences.edit().putString("size", "FIT").putBoolean("sound", true)
                    .putBoolean("fastAudio.palm-tx", false).commit()
                check(read(session).settings == migrated)
                check(JSONObject(sidecar.readText()).has("settings"))
            }
            test("HomeModel edit save and same-model isolation") {
                val first = create()
                val second = create()
                val model = newModel()
                ui { model.edit(first); model.changeMachineSettings(expected); model.saveMachine() }
                check(read(first).settings == expected)
                check(read(second).settings == MachineSettings())
                val reopened = newModel()
                ui { reopened.edit(read(first)) }
                check(reopened.machineDraft?.settings == expected)
            }
            test("HomeModel cancel discards edits without writing") {
                val session = create(expected)
                val sidecar = File(session.folder, "${session.id}.json")
                val before = sidecar.readText()
                val model = newModel()
                ui {
                    model.edit(session)
                    model.changeMachineSettings(MachineSettings(ScreenSize.FILL))
                    model.cancelMachine()
                    model.edit(session)
                }
                check(model.machineDraft?.settings == expected)
                check(sidecar.readText() == before)
            }
            test("Sessions rename and markUsed preserve live sound from a stale Session") {
                val stale = create(expected)
                Sessions.updateSettings(targetContext, stale.id) { it.copy(sound = true) }
                Sessions.rename(targetContext, stale, "S2 renamed")
                Sessions.markUsed(targetContext, stale)
                val current = read(stale)
                check(current.name == "S2 renamed")
                check(current.used > 0L)
                check(current.settings == expected.copy(sound = true))
                val reopened = newModel()
                ui { reopened.edit(stale) }
                check(reopened.machineDraft?.settings?.sound == true)
            }
            test("Add firmware model changes and cancellation retain only draft settings") {
                val before = Sessions.list(targetContext).map { it.id }.toSet()
                val model = newModel()
                ui {
                    model.addMachine()
                    model.chooseMachine(Device.TX)
                    model.changeMachineSettings(expected)
                    model.chooseMachine(Device.E2)
                }
                check(model.machineDraft?.device == Device.E2)
                check(model.machineDraft?.settings == expected)
                ui { model.openFirmware(Device.E2); model.closeFirmware() }
                check(model.machineDraft?.settings == expected)
                ui { model.openFirmware(Device.E2); model.firmwareImported(Device.TX) }
                check(model.machineDraft?.device == Device.TX)
                check(model.machineDraft?.settings == expected.forDevice(Device.E2, Device.TX))
                val saved = Bundle()
                ui { model.saveState(saved) }
                val restored = ui { HomeModel(home).also { it.restore(saved) } }
                check(restored.machineDraft == model.machineDraft)
                ui { restored.cancelMachine(); model.cancelMachine() }
                check(Sessions.list(targetContext).map { it.id }.toSet() == before)
            }
            test("all nine SIBO profiles can be selected and saved") {
                val models = Device.shown.filter { it.sibo }
                check(models.size == 9)
                val model = newModel()
                for (device in models) {
                    ui { model.addMachine(); model.chooseMachine(device) }
                    check(model.machineDraft?.device == device)
                    val ram = device.siboRamSizes.last()
                    val session = create(MachineSettings.defaults(device).copy(siboRamKib = ram), device)
                    check(read(session).settings.siboRamKib == ram)
                    ui { model.cancelMachine() }
                }
            }
            test("3Fax copies a picked file into private machine storage") {
                val device = checkNotNull(Device.byId("psion-3a"))
                val input = File.createTempFile("fax-test-", ".rom", targetContext.cacheDir)
                try {
                    val bytes = ByteArray(SiboAccessories.FAX_BYTES.toInt()) { it.toByte() }
                    input.writeBytes(bytes)
                    val picks = SiboAccessories.Picks(fax = android.net.Uri.fromFile(input).toString())
                    val session = Sessions.createSibo(targetContext, device, MachineSettings.defaults(device), picks) { false }
                    created += session
                    check(SiboAccessories.faxFitted(session.folder))
                    check(File(session.folder, "cards/${SiboAccessories.FAX_FILE}").readBytes().contentEquals(bytes))
                    check(!File(session.folder, ".import.part").exists())
                } finally {
                    input.delete()
                }
            }
            test("busy and deleted machines reject stale edits") {
                val session = create(expected)
                val model = newModel()
                ui { model.copying = true; model.edit(session) }
                check(model.machineDraft == null)
                ui { model.copying = false; model.edit(session); model.changeMachineSettings(MachineSettings()); model.copying = true; model.saveMachine() }
                check(read(session).settings == expected)
                ui { model.copying = false }
                Sessions.delete(targetContext, session)
                ui { model.saveMachine() }
                check(Sessions.read(targetContext, session.id) == null)
                check(model.machineDraft == null)
            }
            runTests()
        } catch (e: Throwable) {
            failures += e.stackTraceToString()
        } finally {
            created.forEach { Sessions.delete(targetContext, it) }
            val edit = preferences.edit().clear()
            original.forEach { (key, value) ->
                when (value) {
                    is Boolean -> edit.putBoolean(key, value)
                    is String -> edit.putString(key, value)
                    is Int -> edit.putInt(key, value)
                    is Long -> edit.putLong(key, value)
                    is Float -> edit.putFloat(key, value)
                    is Set<*> -> @Suppress("UNCHECKED_CAST") edit.putStringSet(key, value as Set<String>)
                }
            }
            edit.commit()
            if (::home.isInitialized) ui { home.finish() }
        }
        finish(if (failures.isEmpty()) Activity.RESULT_OK else Activity.RESULT_CANCELED, Bundle().apply {
            putString("stream", "$passed boundary tests passed, ${failures.size} failed\n" + failures.joinToString("\n"))
            putInt("passed", passed)
            putInt("failed", failures.size)
            // A failure before any test ran still shows up as a run failure.
            if (failures.isNotEmpty()) putString("shortMsg", failures.first().lineSequence().first())
        })
    }
}
