package com.rm.frond

import android.view.KeyEvent
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

// The Series 5mx family's legend sets in RevoKeys: the 5mx's UK differences and the German 5mx Pro.
class RevoKeysFiveMxTest {
    private fun key(code: Int, shift: Boolean = false, fn: Boolean = false) = PalmKeys.Key(code, shift, fn)

    @Test fun fiveMxUkSwapsAtAndTildeFromTheRevo() {
        val l = RevoKeys.layout(Device.byId("psion-5mx")!!, PsionModel.REVO_PLUS)
        assertEquals(RevoKeys.Layout.UK_5MX, l)
        assertEquals(key(KeyEvent.KEYCODE_4, fn = true), RevoKeys.forChar('@', l))
        assertEquals(key(KeyEvent.KEYCODE_4, fn = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_AT, 0, '@'.code, l))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE, shift = true), RevoKeys.forChar('~', l))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE, fn = true), RevoKeys.forChar(':', l))
        assertEquals(key(KeyEvent.KEYCODE_3, shift = true), RevoKeys.forChar('£', l))
        assertEquals(key(KeyEvent.KEYCODE_Y), RevoKeys.forChar('y', l))
        // The Revo's own UK set is unchanged.
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE, shift = true), RevoKeys.forChar('@'))
        assertEquals(key(KeyEvent.KEYCODE_4, fn = true), RevoKeys.forChar('~'))
        assertEquals(RevoKeys.forChar('@', us = true), RevoKeys.forChar('@', RevoKeys.Layout.US))
    }

    @Test fun mc218UsesItsStockEnglishPunctuation() {
        val layout = RevoKeys.layout(Device.byId(Device.PSION_MC218_ID)!!, PsionModel.REVO_PLUS)
        val digits = listOf(KeyEvent.KEYCODE_1, KeyEvent.KEYCODE_2, KeyEvent.KEYCODE_3, KeyEvent.KEYCODE_4,
            KeyEvent.KEYCODE_5, KeyEvent.KEYCODE_6, KeyEvent.KEYCODE_7, KeyEvent.KEYCODE_8, KeyEvent.KEYCODE_9, KeyEvent.KEYCODE_0)
        "!\"#^%&/()\\".forEachIndexed { i, c -> assertEquals("$c", key(digits[i], shift = true), RevoKeys.forChar(c, layout)) }
        "_@£$<>{[]}".forEachIndexed { i, c -> assertEquals("$c", key(digits[i], fn = true), RevoKeys.forChar(c, layout)) }
        assertEquals(key(KeyEvent.KEYCODE_COMMA, shift = true), RevoKeys.forChar('*', layout))
        assertEquals(key(KeyEvent.KEYCODE_PERIOD, fn = true), RevoKeys.forChar('¿', layout))
        assertEquals(key(KeyEvent.KEYCODE_R, fn = true), RevoKeys.forChar('×', layout))
        assertEquals(key(KeyEvent.KEYCODE_S, fn = true), RevoKeys.forChar('€', layout))
        assertEquals(key(KeyEvent.KEYCODE_D, fn = true), RevoKeys.forChar('ð', layout))
        assertEquals(key(KeyEvent.KEYCODE_F, fn = true), RevoKeys.forChar('ù', layout))
        assertEquals(key(KeyEvent.KEYCODE_P, fn = true), RevoKeys.forChar('å', layout))
        assertEquals(key(KeyEvent.KEYCODE_P, shift = true, fn = true), RevoKeys.forChar('Å', layout))
        assertEquals(key(KeyEvent.KEYCODE_U, fn = true), RevoKeys.forChar('–', layout))
    }

    @Test fun germanIsQwertzWithGermanSymbols() {
        val l = RevoKeys.Layout.GERMAN
        assertEquals(key(KeyEvent.KEYCODE_Y), RevoKeys.forChar('z', l))
        assertEquals(key(KeyEvent.KEYCODE_Z, shift = true), RevoKeys.forChar('Y', l))
        assertEquals(key(KeyEvent.KEYCODE_A), RevoKeys.forChar('a', l))
        val shifted = mapOf('!' to KeyEvent.KEYCODE_1, '"' to KeyEvent.KEYCODE_2, '§' to KeyEvent.KEYCODE_3,
            '$' to KeyEvent.KEYCODE_4, '%' to KeyEvent.KEYCODE_5, '&' to KeyEvent.KEYCODE_6, '?' to KeyEvent.KEYCODE_7,
            '(' to KeyEvent.KEYCODE_8, ')' to KeyEvent.KEYCODE_9, '\'' to KeyEvent.KEYCODE_0,
            '*' to KeyEvent.KEYCODE_APOSTROPHE, ';' to KeyEvent.KEYCODE_COMMA, ':' to KeyEvent.KEYCODE_PERIOD)
        for ((c, code) in shifted) assertEquals("$c", key(code, shift = true), RevoKeys.forChar(c, l))
        val fn = mapOf('_' to KeyEvent.KEYCODE_1, '/' to KeyEvent.KEYCODE_2, '\\' to KeyEvent.KEYCODE_3,
            '~' to KeyEvent.KEYCODE_4, '<' to KeyEvent.KEYCODE_5, '>' to KeyEvent.KEYCODE_6, '[' to KeyEvent.KEYCODE_7,
            ']' to KeyEvent.KEYCODE_8, '{' to KeyEvent.KEYCODE_9, '}' to KeyEvent.KEYCODE_0, '@' to KeyEvent.KEYCODE_Q,
            '€' to KeyEvent.KEYCODE_E, 'ü' to KeyEvent.KEYCODE_U, 'ö' to KeyEvent.KEYCODE_O, 'ß' to KeyEvent.KEYCODE_P,
            'ä' to KeyEvent.KEYCODE_A, '+' to KeyEvent.KEYCODE_K, '-' to KeyEvent.KEYCODE_L, '=' to KeyEvent.KEYCODE_APOSTROPHE)
        for ((c, code) in fn) assertEquals("$c", key(code, fn = true), RevoKeys.forChar(c, l))
        assertEquals(key(KeyEvent.KEYCODE_APOSTROPHE), RevoKeys.forChar('#', l))
        assertEquals(key(KeyEvent.KEYCODE_SPACE), RevoKeys.forChar(' ', l))
        assertNull(RevoKeys.forChar('£', l))
        assertEquals(11, RevoKeys.forText("Grüße, Welt", l).size)
    }

    @Test fun geofoxTextFollowsTheEepromKeyboard() {
        val geofox = Device.byId(Device.GEOFOX_ID)!!
        val uk = RevoKeys.layout(geofox, PsionModel.REVO_PLUS, "uk")
        val us = RevoKeys.layout(geofox, PsionModel.REVO_PLUS, "us")
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_3, shift = true), RevoKeys.forChar('£', uk))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_APOSTROPHE, shift = true), RevoKeys.forChar('@', uk))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_2, shift = true), RevoKeys.forChar('@', us))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_3, shift = true), RevoKeys.forChar('#', us))
        assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_NUMPAD_0, 0, '0'.code, us))
    }

    @Test fun osarisTextFollowsTheRomKeyboard() {
        val osaris = Device.byId(Device.OSARIS_ID)!!
        val english = RevoKeys.layout(osaris, PsionModel.REVO_PLUS, "uk")
        val french = RevoKeys.layout(osaris, PsionModel.REVO_PLUS, "french")
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_Y, fn = true), RevoKeys.forChar('+', english))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_Q, shift = true), RevoKeys.forChar('A', french))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_APOSTROPHE), RevoKeys.forChar('m', french))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_2, shift = true), RevoKeys.forChar('é', french))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_M), RevoKeys.forChar(',', french))
    }

    @Test fun series5TextFollowsTheRomKeyboard() {
        val device = Device.byId(Device.PSION_SERIES_5_ID)!!
        fun layout(state: String) = RevoKeys.layout(device, PsionModel.REVO_PLUS, coreLayout = state)
        val uk = layout("uk")
        val dutch = layout("dutch")
        val italian = layout("italian")
        val german = layout("german")
        assertEquals(RevoKeys.forText("y,./@", uk), RevoKeys.forText("y,./@", dutch))
        assertEquals(listOf(key(KeyEvent.KEYCODE_Z), key(KeyEvent.KEYCODE_PERIOD),
            key(KeyEvent.KEYCODE_COMMA), key(KeyEvent.KEYCODE_E, fn = true)), RevoKeys.forText("y,.°", german))
        assertEquals(listOf(key(KeyEvent.KEYCODE_J, fn = true), key(KeyEvent.KEYCODE_7, shift = true),
            key(KeyEvent.KEYCODE_0, shift = true)), RevoKeys.forText("à/^", italian))
        for (layout in listOf(uk, dutch, italian, german)) {
            assertNull(RevoKeys.forChar('€', layout))
            assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_INSERT, 0, 'x'.code, layout))
        }
    }

    @Test fun proTypedTextFollowsTheBootedOsAndPhysicalControlsStayWithSdl() {
        val pro = Device.byId(Device.PSION_5MX_PRO_ID)!!
        val german = RevoKeys.layout(pro, PsionModel.REVO_PLUS)
        val english = RevoKeys.layout(pro, PsionModel.REVO_PLUS, coreLayout = "uk")
        assertEquals(listOf(key(KeyEvent.KEYCODE_Z), key(KeyEvent.KEYCODE_Q, fn = true)), RevoKeys.forText("y@", german))
        assertEquals(listOf(key(KeyEvent.KEYCODE_Y), key(KeyEvent.KEYCODE_4, fn = true)), RevoKeys.forText("y@", english))
        assertEquals(key(KeyEvent.KEYCODE_O, fn = true), RevoKeys.hardwareKey(KeyEvent.KEYCODE_SEMICOLON, 0, 'ö'.code, german))
        for (code in listOf(KeyEvent.KEYCODE_INSERT, KeyEvent.KEYCODE_MOVE_HOME, KeyEvent.KEYCODE_PAGE_UP)) {
            assertNull(RevoKeys.hardwareKey(code, 0, 'x'.code, english))
            assertNull(RevoKeys.hardwareKey(code, 0, 'x'.code, german))
        }
    }
}
