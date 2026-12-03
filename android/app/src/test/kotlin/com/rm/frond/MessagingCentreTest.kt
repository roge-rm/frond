package com.rm.frond

import org.json.JSONObject
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class MessagingCentreTest {
    @get:Rule val temp = TemporaryFolder()

    @Test fun queuedPictureKeepsItsBytesAndRoutesAcrossReopen() {
        val root = temp.root.resolve("messages").path
        fun native(op: String, arg: String, text: String = "", flags: Int = 0, bytes: ByteArray? = null) =
            MessagingNative.query(root, op, arg, text.toByteArray(Charsets.UTF_8), flags, bytes)!!
        fun query(op: String, arg: String, text: String = "", flags: Int = 0, bytes: ByteArray? = null) =
            JSONObject(native(op, arg, text, flags, bytes).toString(Charsets.UTF_8))
        val primary = query("register", "primary", flags = 3).getString("number")
        val copy = query("register", "copy", flags = 1).getString("number")
        assertNotEquals(primary, copy)
        val picture = byteArrayOf(0xff.toByte(), 0xd8.toByte(), 1, 2, 0xff.toByte(), 0xd9.toByte())
        assertFalse(query("send", copy, "Picture 📷", bytes = picture).getBoolean("ok"))
        assertTrue(query("send", primary, "Picture 📷", bytes = picture).getBoolean("ok"))
        assertEquals(primary, query("register", "primary", flags = 3).getString("number"))
        assertEquals(0, query("messages", copy).getJSONArray("messages").length())
        val row = query("messages", primary).getJSONArray("messages").getJSONObject(0)
        assertEquals(MessagingCentre.centreNumber, row.getString("sender"))
        assertEquals("Queued", MessagingCentre.status(row.getInt("state")))
        assertEquals("Picture 📷", row.getString("text"))
        val id = row.getLong("id").toString()
        assertArrayEquals(picture, native("attachment", id))
        assertTrue(query("discard", id).getBoolean("ok"))
        val discarded = query("messages", primary).getJSONArray("messages").getJSONObject(0)
        assertEquals("Discarded", MessagingCentre.status(discarded.getInt("state")))
        assertEquals(0, native("attachment", id).size)
    }
}
