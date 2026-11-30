package com.rm.frond

import android.view.KeyEvent

// Characters to key presses on the Psion Revo's keyboard, UK or US (the Diamond Mako and the 618c), and the
// Series 5mx family's (Layout). The core
// maps host keys to the Revo's KSCAN matrix by position (native/BuiltInKeyboardMapping.h revoHostKey: letters,
// digits, ' , . Space, Enter, Tab, Del, Esc, Shift, Ctrl, Alt as Fn, Menu and the arrows), so a character is
// typed as the Revo key with its legend, with Shift or Fn held, as the legends in DeviceControls' revoArt and
// EPOC's key maps (Ekdata UK, EkData2 US) give them.
object RevoKeys {
    private fun symbols(us: Boolean): Map<Char, PalmKeys.Key> = buildMap {
        val quote = KeyEvent.KEYCODE_APOSTROPHE
        (if (us) "!@#$%^&*()" else "!\"£$%^&*()").forEachIndexed { i, c -> put(c, PalmKeys.Key(digit(i), shift = true)) }
        (if (us) "_~\\/<>[]{}" else "_#\\~<>[]{}").forEachIndexed { i, c -> put(c, PalmKeys.Key(digit(i), fn = true)) }
        if (us) {
            put(':', PalmKeys.Key(quote))
            put('"', PalmKeys.Key(quote, shift = true))
            put(';', PalmKeys.Key(quote, fn = true))
            put('?', PalmKeys.Key(KeyEvent.KEYCODE_COMMA, shift = true))
            put('\'', PalmKeys.Key(KeyEvent.KEYCODE_PERIOD, shift = true))
            put('|', PalmKeys.Key(KeyEvent.KEYCODE_L, fn = true))
        } else {
            put('\'', PalmKeys.Key(quote))
            put('@', PalmKeys.Key(quote, shift = true))
            put(':', PalmKeys.Key(quote, fn = true))
            put('/', PalmKeys.Key(KeyEvent.KEYCODE_COMMA, shift = true))
            put('?', PalmKeys.Key(KeyEvent.KEYCODE_PERIOD, shift = true))
            put(';', PalmKeys.Key(KeyEvent.KEYCODE_L, fn = true))
        }
        put(',', PalmKeys.Key(KeyEvent.KEYCODE_COMMA))
        put('.', PalmKeys.Key(KeyEvent.KEYCODE_PERIOD))
        put('€', PalmKeys.Key(KeyEvent.KEYCODE_E, fn = true))
        put('×', PalmKeys.Key(KeyEvent.KEYCODE_Y, fn = true))
        put('÷', PalmKeys.Key(KeyEvent.KEYCODE_U, fn = true))
        put('+', PalmKeys.Key(KeyEvent.KEYCODE_I, fn = true))
        put('-', PalmKeys.Key(KeyEvent.KEYCODE_O, fn = true))
        put('=', PalmKeys.Key(KeyEvent.KEYCODE_P, fn = true))
        put(' ', PalmKeys.Key(KeyEvent.KEYCODE_SPACE))
        put('\u00a0', PalmKeys.Key(KeyEvent.KEYCODE_SPACE))
        put('\n', PalmKeys.Key(KeyEvent.KEYCODE_ENTER))
        put('\r', PalmKeys.Key(KeyEvent.KEYCODE_ENTER))
        put('\t', PalmKeys.Key(KeyEvent.KEYCODE_TAB))
        put('\b', PalmKeys.Key(KeyEvent.KEYCODE_DEL))
        // Soft keyboards' curly quotes and dashes.
        val apostrophe = getValue('\'')
        val doubleQuote = getValue('"')
        put('‘', apostrophe)
        put('’', apostrophe)
        put('“', doubleQuote)
        put('”', doubleQuote)
        put('–', PalmKeys.Key(KeyEvent.KEYCODE_O, fn = true))
    }
    private val uk = symbols(us = false)
    private val usKeys = symbols(us = true)

    // The legend sets used by DeviceControls' revoArt.
    enum class Layout { UK, US, UK_5MX, MC218, GERMAN }

    // The 5mx's UK keyboard has @ under Fn on 4 and ~ shifted on the quote key, where the Revo has them the
    // other way round.
    private val uk5mx = uk + mapOf(
        '@' to PalmKeys.Key(digit(3), fn = true),
        '~' to PalmKeys.Key(KeyEvent.KEYCODE_APOSTROPHE, shift = true),
    )

    private val mc218: Map<Char, PalmKeys.Key> = buildMap {
        putAll(uk)
        "!\"#^%&/()\\".forEachIndexed { i, c -> put(c, PalmKeys.Key(digit(i), shift = true)) }
        "_@£$<>{[]}".forEachIndexed { i, c -> put(c, PalmKeys.Key(digit(i), fn = true)) }
        put('~', PalmKeys.Key(KeyEvent.KEYCODE_APOSTROPHE, shift = true))
        put('*', PalmKeys.Key(KeyEvent.KEYCODE_COMMA, shift = true))
        put('¿', PalmKeys.Key(KeyEvent.KEYCODE_PERIOD, fn = true))
        for ((key, symbol) in "qwertyuiopasdfgklzxcnm".zip("¡éè×÷+-=òåà€ðùìç;¨`´ñö")) {
            put(symbol, PalmKeys.Key(letter(key - 'a', german = false), fn = true))
        }
        for ((key, symbol) in "adefgkmnopw".zip("ÀÐÈÙÌÇÖÑÒÅÉ")) {
            put(symbol, PalmKeys.Key(letter(key - 'a', german = false), shift = true, fn = true))
        }
        put('–', getValue('-'))
    }

    // The German 5mx Pro: QWERTZ, with Z on the key in the Revo's Y place and Y in its Z place (letters are
    // mapped in forChar), German shifted digits and its Fn symbols, umlauts and sharp s.
    private val german: Map<Char, PalmKeys.Key> = buildMap {
        val quote = KeyEvent.KEYCODE_APOSTROPHE
        "!\"§$%&?()'".forEachIndexed { i, c -> put(c, PalmKeys.Key(digit(i), shift = true)) }
        "_/\\~<>[]{}".forEachIndexed { i, c -> put(c, PalmKeys.Key(digit(i), fn = true)) }
        put('#', PalmKeys.Key(quote))
        put('*', PalmKeys.Key(quote, shift = true))
        put('=', PalmKeys.Key(quote, fn = true))
        put(',', PalmKeys.Key(KeyEvent.KEYCODE_COMMA))
        put(';', PalmKeys.Key(KeyEvent.KEYCODE_COMMA, shift = true))
        put('.', PalmKeys.Key(KeyEvent.KEYCODE_PERIOD))
        put(':', PalmKeys.Key(KeyEvent.KEYCODE_PERIOD, shift = true))
        for ((c, code) in listOf(
            '@' to KeyEvent.KEYCODE_Q, '^' to KeyEvent.KEYCODE_W, '€' to KeyEvent.KEYCODE_E, '°' to KeyEvent.KEYCODE_R,
            'ü' to KeyEvent.KEYCODE_U, 'µ' to KeyEvent.KEYCODE_I, 'ö' to KeyEvent.KEYCODE_O, 'ß' to KeyEvent.KEYCODE_P,
            'ä' to KeyEvent.KEYCODE_A, '×' to KeyEvent.KEYCODE_H, '÷' to KeyEvent.KEYCODE_J, '+' to KeyEvent.KEYCODE_K,
            '-' to KeyEvent.KEYCODE_L,
        )) put(c, PalmKeys.Key(code, fn = true))
        for (c in " \u00a0\n\r\t\b") put(c, uk.getValue(c))
        val apostrophe = getValue('\'')
        val doubleQuote = getValue('"')
        put('‘', apostrophe)
        put('’', apostrophe)
        put('“', doubleQuote)
        put('”', doubleQuote)
        put('–', getValue('-'))
    }

    // Digit key i of 1 2 3 4 5 6 7 8 9 0.
    private fun digit(i: Int) = if (i == 9) KeyEvent.KEYCODE_0 else KeyEvent.KEYCODE_1 + i

    // The key for a character, or null when the Revo has none. us picks the US keyboard.
    fun forChar(c: Char, us: Boolean = false): PalmKeys.Key? = forChar(c, if (us) Layout.US else Layout.UK)

    // The key for a character on a legend set, or null when it has none.
    fun forChar(c: Char, layout: Layout): PalmKeys.Key? {
        val german = layout == Layout.GERMAN
        return when (c) {
            in 'a'..'z' -> PalmKeys.Key(letter(c - 'a', german))
            in 'A'..'Z' -> PalmKeys.Key(letter(c - 'A', german), shift = true)
            in '0'..'9' -> PalmKeys.Key(KeyEvent.KEYCODE_0 + (c - '0'))
            else -> when (layout) {
                Layout.UK -> uk
                Layout.US -> usKeys
                Layout.UK_5MX -> uk5mx
                Layout.MC218 -> mc218
                Layout.GERMAN -> this.german
            }[c]
        }
    }

    // Letter i of a to z, Y and Z swapped on the German keyboard.
    private fun letter(i: Int, german: Boolean): Int {
        val code = KeyEvent.KEYCODE_A + i
        return when {
            !german -> code
            code == KeyEvent.KEYCODE_Y -> KeyEvent.KEYCODE_Z
            code == KeyEvent.KEYCODE_Z -> KeyEvent.KEYCODE_Y
            else -> code
        }
    }

    fun forText(text: CharSequence, us: Boolean = false): List<PalmKeys.Key> = text.mapNotNull { forChar(it, us) }

    fun forText(text: CharSequence, layout: Layout): List<PalmKeys.Key> = text.mapNotNull { forChar(it, layout) }

    fun layout(device: Device, model: PsionModel, proEnglish: Boolean = false): Layout = when {
        device.id == Device.PSION_MC218_ID -> Layout.MC218
        device.psion5mxPro && !proEnglish -> Layout.GERMAN
        device.psion5mxFamily -> Layout.UK_5MX
        usKeyboard(device, model) -> Layout.US
        else -> Layout.UK
    }

    // The 618c and the Revo Plus set to the Diamond Mako use the US keyboard.
    fun usKeyboard(device: Device, model: PsionModel): Boolean =
        device.id == "psion-revo-618c" || (device.id == MachineSettings.PSION_REVO_PLUS && model == PsionModel.MAKO)

    // Phone keys the core maps to Revo keys by position (revoHostKey); every other key with a character
    // is typed as that character.
    private val placed = setOf(
        KeyEvent.KEYCODE_ESCAPE, KeyEvent.KEYCODE_DEL, KeyEvent.KEYCODE_FORWARD_DEL, KeyEvent.KEYCODE_ENTER,
        KeyEvent.KEYCODE_NUMPAD_ENTER, KeyEvent.KEYCODE_TAB, KeyEvent.KEYCODE_SPACE, KeyEvent.KEYCODE_APOSTROPHE,
        KeyEvent.KEYCODE_COMMA, KeyEvent.KEYCODE_PERIOD, KeyEvent.KEYCODE_SHIFT_LEFT, KeyEvent.KEYCODE_SHIFT_RIGHT,
        KeyEvent.KEYCODE_CTRL_LEFT, KeyEvent.KEYCODE_CTRL_RIGHT, KeyEvent.KEYCODE_ALT_LEFT, KeyEvent.KEYCODE_ALT_RIGHT,
        KeyEvent.KEYCODE_MENU, KeyEvent.KEYCODE_F1, KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN,
        KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT,
    ) + (KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z) + (KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9)
    // On the US keyboard the Revo's ' , . key has : , . on it, Shift ? and ', so the phone's own ' , . keys
    // are typed by their character there.
    private val placedUs = placed - setOf(KeyEvent.KEYCODE_APOSTROPHE, KeyEvent.KEYCODE_COMMA, KeyEvent.KEYCODE_PERIOD)
    private val placedFiveMx = placed + setOf(KeyEvent.KEYCODE_INSERT, KeyEvent.KEYCODE_MOVE_HOME, KeyEvent.KEYCODE_PAGE_UP)
    private const val COMMAND = KeyEvent.META_CTRL_ON or KeyEvent.META_META_ON

    // A phone keyboard key the core has no Revo key for, typed as its character (char is the event's
    // unicodeChar, so Shift+= is +). Null for the keys the core maps itself, keys with no character,
    // Ctrl or Meta held, and characters the Revo can't type.
    fun hardwareKey(keyCode: Int, metaState: Int, char: Int, us: Boolean = false): PalmKeys.Key? =
        hardwareKey(keyCode, metaState, char, if (us) Layout.US else Layout.UK)

    fun hardwareKey(keyCode: Int, metaState: Int, char: Int, layout: Layout): PalmKeys.Key? {
        val positioned = when (layout) {
            Layout.UK -> placed
            Layout.US -> placedUs
            Layout.UK_5MX, Layout.MC218, Layout.GERMAN -> placedFiveMx
        }
        if (keyCode in positioned || metaState and COMMAND != 0 || char !in 1..0xffff) return null
        return forChar(char.toChar(), layout)
    }

    // The phone's Shift and Alt keys held in metaState. They already reach the core as the Revo's Shift and
    // Fn, so they're let go around a character typed with hardwareKey.
    fun heldModifiers(metaState: Int): List<Int> = listOfNotNull(
        KeyEvent.KEYCODE_SHIFT_LEFT.takeIf { metaState and KeyEvent.META_SHIFT_LEFT_ON != 0 },
        KeyEvent.KEYCODE_SHIFT_RIGHT.takeIf { metaState and KeyEvent.META_SHIFT_RIGHT_ON != 0 },
        KeyEvent.KEYCODE_ALT_LEFT.takeIf { metaState and KeyEvent.META_ALT_LEFT_ON != 0 },
        KeyEvent.KEYCODE_ALT_RIGHT.takeIf { metaState and KeyEvent.META_ALT_RIGHT_ON != 0 },
    )
}
