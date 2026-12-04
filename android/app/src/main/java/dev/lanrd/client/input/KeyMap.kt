package dev.lanrd.client.input

import android.view.KeyEvent

/** A Windows virtual-key code and whether it needs KEYEVENTF_EXTENDEDKEY. */
data class WinKey(val vk: Int, val extended: Boolean = false)

/**
 * KeyMap (PLAN.md 6.2.10): Android KEYCODE_* -> Windows VK. Pure; JVM-tested (KeyEvent's
 * constants are compile-time constants). US-layout punctuation maps to the VK_OEM_* keys.
 */
object KeyMap {
    object Vk {
        const val BACK = 0x08
        const val TAB = 0x09
        const val RETURN = 0x0D
        const val ESCAPE = 0x1B
        const val SPACE = 0x20
        const val PRIOR = 0x21
        const val NEXT = 0x22
        const val END = 0x23
        const val HOME = 0x24
        const val LEFT = 0x25
        const val UP = 0x26
        const val RIGHT = 0x27
        const val DOWN = 0x28
        const val INSERT = 0x2D
        const val DELETE = 0x2E
        const val LWIN = 0x5B
        const val F1 = 0x70
        const val LSHIFT = 0xA0
        const val RSHIFT = 0xA1
        const val LCONTROL = 0xA2
        const val RCONTROL = 0xA3
        const val LMENU = 0xA4
        const val RMENU = 0xA5
        const val OEM_1 = 0xBA // ;:
        const val OEM_PLUS = 0xBB // =+
        const val OEM_COMMA = 0xBC
        const val OEM_MINUS = 0xBD
        const val OEM_PERIOD = 0xBE
        const val OEM_2 = 0xBF // /?
        const val OEM_3 = 0xC0 // `~
        const val OEM_4 = 0xDB // [{
        const val OEM_5 = 0xDC // \|
        const val OEM_6 = 0xDD // ]}
        const val OEM_7 = 0xDE // '"
    }

    private val fixed = mapOf(
        KeyEvent.KEYCODE_ENTER to WinKey(Vk.RETURN),
        KeyEvent.KEYCODE_NUMPAD_ENTER to WinKey(Vk.RETURN, true),
        KeyEvent.KEYCODE_ESCAPE to WinKey(Vk.ESCAPE),
        KeyEvent.KEYCODE_TAB to WinKey(Vk.TAB),
        KeyEvent.KEYCODE_SPACE to WinKey(Vk.SPACE),
        KeyEvent.KEYCODE_DEL to WinKey(Vk.BACK),
        KeyEvent.KEYCODE_FORWARD_DEL to WinKey(Vk.DELETE, true),
        KeyEvent.KEYCODE_DPAD_UP to WinKey(Vk.UP, true),
        KeyEvent.KEYCODE_DPAD_DOWN to WinKey(Vk.DOWN, true),
        KeyEvent.KEYCODE_DPAD_LEFT to WinKey(Vk.LEFT, true),
        KeyEvent.KEYCODE_DPAD_RIGHT to WinKey(Vk.RIGHT, true),
        KeyEvent.KEYCODE_MOVE_HOME to WinKey(Vk.HOME, true),
        KeyEvent.KEYCODE_MOVE_END to WinKey(Vk.END, true),
        KeyEvent.KEYCODE_PAGE_UP to WinKey(Vk.PRIOR, true),
        KeyEvent.KEYCODE_PAGE_DOWN to WinKey(Vk.NEXT, true),
        KeyEvent.KEYCODE_INSERT to WinKey(Vk.INSERT, true),
        KeyEvent.KEYCODE_SHIFT_LEFT to WinKey(Vk.LSHIFT),
        KeyEvent.KEYCODE_SHIFT_RIGHT to WinKey(Vk.RSHIFT),
        KeyEvent.KEYCODE_CTRL_LEFT to WinKey(Vk.LCONTROL),
        KeyEvent.KEYCODE_CTRL_RIGHT to WinKey(Vk.RCONTROL, true),
        KeyEvent.KEYCODE_ALT_LEFT to WinKey(Vk.LMENU),
        KeyEvent.KEYCODE_ALT_RIGHT to WinKey(Vk.RMENU, true),
        KeyEvent.KEYCODE_META_LEFT to WinKey(Vk.LWIN, true),
        KeyEvent.KEYCODE_META_RIGHT to WinKey(Vk.LWIN, true),
        KeyEvent.KEYCODE_GRAVE to WinKey(Vk.OEM_3),
        KeyEvent.KEYCODE_MINUS to WinKey(Vk.OEM_MINUS),
        KeyEvent.KEYCODE_EQUALS to WinKey(Vk.OEM_PLUS),
        KeyEvent.KEYCODE_LEFT_BRACKET to WinKey(Vk.OEM_4),
        KeyEvent.KEYCODE_RIGHT_BRACKET to WinKey(Vk.OEM_6),
        KeyEvent.KEYCODE_BACKSLASH to WinKey(Vk.OEM_5),
        KeyEvent.KEYCODE_SEMICOLON to WinKey(Vk.OEM_1),
        KeyEvent.KEYCODE_APOSTROPHE to WinKey(Vk.OEM_7),
        KeyEvent.KEYCODE_COMMA to WinKey(Vk.OEM_COMMA),
        KeyEvent.KEYCODE_PERIOD to WinKey(Vk.OEM_PERIOD),
        KeyEvent.KEYCODE_SLASH to WinKey(Vk.OEM_2),
    )

    /** The Windows key for an Android key code, or null if it has none. */
    fun map(keyCode: Int): WinKey? = when (keyCode) {
        in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z -> WinKey('A'.code + (keyCode - KeyEvent.KEYCODE_A))
        in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> WinKey('0'.code + (keyCode - KeyEvent.KEYCODE_0))
        in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12 -> WinKey(Vk.F1 + (keyCode - KeyEvent.KEYCODE_F1))
        else -> fixed[keyCode]
    }

    fun isModifier(vk: Int): Boolean = vk in Vk.LSHIFT..Vk.RMENU || vk == Vk.LWIN
}
