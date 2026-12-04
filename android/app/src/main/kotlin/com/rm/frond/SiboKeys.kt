package com.rm.frond

import android.view.KeyEvent

// Series 3a and Pocket Book II key legends. Alt holds the Psion or Acorn key.
internal object SiboKeys {
    private val symbols = buildMap<Char, PalmKeys.Key> {
        ")!\"£$%^&?(".forEachIndexed { digit, c ->
            put(c, PalmKeys.Key(KeyEvent.KEYCODE_0 + digit, shift = true))
        }
        for ((c, digit) in listOf(']' to 0, '#' to 2, '\\' to 3, '~' to 4, '\'' to 5, '@' to 6, '{' to 7, '}' to 8, '[' to 9))
            put(c, PalmKeys.Key(KeyEvent.KEYCODE_0 + digit, fn = true))

        fun pair(plain: Char, shifted: Char, code: Int) {
            put(plain, PalmKeys.Key(code))
            put(shifted, PalmKeys.Key(code, shift = true))
        }
        pair('+', '=', KeyEvent.KEYCODE_EQUALS)
        pair('-', '_', KeyEvent.KEYCODE_MINUS)
        pair('*', ':', KeyEvent.KEYCODE_SEMICOLON)
        pair('/', ';', KeyEvent.KEYCODE_SLASH)
        pair(',', '<', KeyEvent.KEYCODE_COMMA)
        pair('.', '>', KeyEvent.KEYCODE_PERIOD)
        for (c in " \u00a0\n\r\t\b") PalmKeys.forChar(c)?.let { put(c, it) }
        for (c in "‘’") put(c, getValue('\''))
        for (c in "“”") put(c, getValue('"'))
    }

    private val asic1Symbols = symbols - ';' + mapOf(
        '?' to PalmKeys.Key(KeyEvent.KEYCODE_SLASH, shift = true),
        '(' to PalmKeys.Key(KeyEvent.KEYCODE_9, shift = true),
    )

    private val sienaSymbols = buildMap<Char, PalmKeys.Key> {
        fun pair(plain: Char, shifted: Char, code: Int) {
            put(plain, PalmKeys.Key(code))
            put(shifted, PalmKeys.Key(code, shift = true))
        }
        pair(';', ':', KeyEvent.KEYCODE_SEMICOLON)
        pair('/', '?', KeyEvent.KEYCODE_SLASH)
        pair('-', '_', KeyEvent.KEYCODE_MINUS)
        pair('=', '%', KeyEvent.KEYCODE_EQUALS)
        pair(',', '<', KeyEvent.KEYCODE_COMMA)
        pair('.', '>', KeyEvent.KEYCODE_PERIOD)
        put('+', PalmKeys.Key(KeyEvent.KEYCODE_NUMPAD_ADD))
        put('*', PalmKeys.Key(KeyEvent.KEYCODE_NUMPAD_MULTIPLY))
        for (c in "  \n\r\t\b") PalmKeys.forChar(c)?.let { put(c, it) }
    }

    private val workaboutSymbols = buildMap<Char, PalmKeys.Key> {
        ";!\"£$%^&()".forEachIndexed { digit, c ->
            put(c, PalmKeys.Key(KeyEvent.KEYCODE_0 + digit, shift = true))
        }
        fun pair(plain: Char, shifted: Char, code: Int) {
            put(plain, PalmKeys.Key(code))
            put(shifted, PalmKeys.Key(code, shift = true))
        }
        pair('+', '=', KeyEvent.KEYCODE_NUMPAD_ADD)
        pair('*', ':', KeyEvent.KEYCODE_NUMPAD_MULTIPLY)
        pair('-', '_', KeyEvent.KEYCODE_MINUS)
        pair('/', '?', KeyEvent.KEYCODE_SLASH)
        pair('.', ',', KeyEvent.KEYCODE_PERIOD)
        for (c in " \u00a0\n\r\t\b") PalmKeys.forChar(c)?.let { put(c, it) }
    }

    private val workaboutLaserSymbols = workaboutSymbols - setOf('=', ':', '_', '?') + mapOf(
        '+' to PalmKeys.Key(KeyEvent.KEYCODE_MINUS, shift = true),
        '*' to PalmKeys.Key(KeyEvent.KEYCODE_SLASH, shift = true),
    )

    fun forWorkaboutText(text: CharSequence, laser: Boolean = false): List<PalmKeys.Key> {
        val symbols = if (laser) workaboutLaserSymbols else workaboutSymbols
        return text.mapNotNull {
            if (it in 'a'..'z' || it in 'A'..'Z' || it in '0'..'9') PalmKeys.forChar(it) else symbols[it]
        }
    }

    fun forSienaText(text: CharSequence): List<PalmKeys.Key> = text.mapNotNull {
        if (it in 'a'..'z' || it in 'A'..'Z' || it in '0'..'9') PalmKeys.forChar(it)
        else sienaSymbols[it]
    }

    fun forText(text: CharSequence, asic1: Boolean = false): List<PalmKeys.Key> = text.mapNotNull {
        when (it) {
            in 'a'..'z', in 'A'..'Z', in '0'..'9' -> PalmKeys.forChar(it)
            else -> (if (asic1) asic1Symbols else symbols)[it]
        }
    }
}
