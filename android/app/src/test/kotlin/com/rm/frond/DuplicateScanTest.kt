package com.rm.frond

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DuplicateScanTest {
    private val scan = DuplicateScan(JSONObject("""
        {"undo":true,"rows":[
          {"a":91,"b":93,"revA":2,"revB":8,"exact":true,"kind":"tasks","left":{"summary":"Test"}},
          {"a":94,"b":97,"revA":5,"revB":6,"exact":false,"kind":"contacts",
           "left":{"name":"Lee","phone":"1234"},"right":{"name":"Lee","phone":"2345","note":"Weekdays"}},
          {"a":91,"b":99,"revA":2,"revB":3,"exact":true,"kind":"tasks","left":{"summary":"Test"}}
        ]}
    """))

    @Test fun bulkOnlyIncludesIdenticalPairs() {
        assertTrue(scan.undo)
        assertEquals(99L, scan.bulk(setOf(scan.pairs.first().key)).getJSONObject(0).getLong("b"))
        val rows = scan.bulk().objects()
        assertEquals(listOf(93L, 99L), rows.map { it.getLong("b") })
        assertTrue(rows.all { it.getBoolean("exact") })
        assertEquals(8L, rows.first().getLong("revB"))
        assertFalse(DuplicateScan(JSONObject("""{"undo":false,"rows":[]}""")).undo)
    }

    @Test fun winnerAndRevisionStayTogetherWithoutSendingFieldValues() {
        val pair = scan.possible.single()
        assertEquals(listOf("note", "phone"), pair.fields.filter { it.differs }.map { it.key })
        assertEquals("94/5/97/6", pair.key)
        assertEquals(94L, pair.decision().getLong("a"))
        val decision = pair.decision(right = true)
        assertEquals(97L, decision.getLong("a"))
        assertEquals(6L, decision.getLong("revA"))
        assertEquals(94L, decision.getLong("b"))
        assertEquals(5L, decision.getLong("revB"))
        assertFalse(decision.getBoolean("exact"))
        assertEquals(5, decision.length())
    }
}
