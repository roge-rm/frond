package com.rm.frond

import java.io.File
import org.junit.Assert.*
import org.junit.Test
import org.junit.Rule
import org.junit.rules.TemporaryFolder

class PalmApplicationsTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun busyListChecksPowerWithoutWaking() {
        var state = "asleep wakes=3"
        val commands = mutableListOf<String>()
        val client = PalmApplications({ command, _ ->
            commands += command
            ControlLink.Reply(true, "power", state)
        }, { error("Unexpected confirmation") })
        assertFalse(client.sleeping("locked"))
        assertTrue(client.sleeping("busy"))
        state = "awake wakes=4"
        assertFalse(client.sleeping("busy"))
        assertEquals(listOf("power-state", "power-state"), commands)
    }

    @Test fun removalUsesListedIdAndRelatedNames() {
        val commands = mutableListOf<String>()
        val client = PalmApplications({ command, argument ->
            commands += "$command $argument"
            ControlLink.Reply(true, "applications", "abc LRU 54657374 4442 414243\nrom L 524f4d\n")
        }, { error("Unexpected replacement") })
        val row = client.list().single()
        assertEquals("Test", row.name)
        assertEquals(listOf("DB", "ABC"), row.related)
        client.remove(requireNotNull(row.token))
        assertEquals("applications-remove abc confirmed", commands.last())
    }

    @Test fun replaceOnlyAfterConfirmation() {
        val file = tmp.newFile()
        file.writeBytes("Hello".toByteArray().copyOf(78))
        for (agree in listOf(false, true)) {
            val commands = mutableListOf<String>()
            val client = PalmApplications({ _, argument ->
                commands += argument
                if (commands.size == 1) ControlLink.Reply(false, "alreadyExists", "opaque")
                else ControlLink.Reply(true, "needs-reset", "Reset the handheld.")
            }, { name -> assertEquals("Hello", name); agree })
            val result = runCatching { client.install(file) }
            if (agree) {
                assertEquals("Reset the handheld.", result.getOrThrow())
                assertEquals(listOf("- ${file.path}", "opaque ${file.path}"), commands)
            } else {
                assertEquals("Cancelled.", result.exceptionOrNull()?.message)
                assertEquals(listOf("- ${file.path}"), commands)
            }
        }
    }

    @Test fun changedRefreshesWithoutRetry() {
        val file = tmp.newFile()
        file.writeBytes("Hello".toByteArray().copyOf(78))
        val calls = mutableListOf<String>()
        val client = PalmApplications({ command, _ ->
            calls += command
            ControlLink.Reply(false, if (calls.size == 1) "alreadyExists" else "changed", "opaque")
        }, { true })
        assertEquals("The application changed. Choose the file again.",
            runCatching { client.install(file) }.exceptionOrNull()?.message)
        assertEquals(listOf("applications-install", "applications-install", "applications-list"), calls)
    }

    @Test fun cleanupLeavesOtherFilesAndActiveStage() {
        val dir = tmp.newFolder("install-palm-tx")
        val staged = File(dir, "package-1.pdb").apply { createNewFile() }
        val user = File(dir, "chosen.pdb").apply { createNewFile() }
        PalmDatabases.clearStage(tmp.root, "palm-tx")
        assertFalse(staged.exists())
        assertTrue(user.exists())
        staged.createNewFile()
        PalmDatabases.clearStage(tmp.root, "palm-tx")
        assertTrue(staged.exists())
    }
}
