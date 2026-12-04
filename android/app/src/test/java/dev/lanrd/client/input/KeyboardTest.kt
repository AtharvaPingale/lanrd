package dev.lanrd.client.input

import android.view.KeyEvent
import dev.lanrd.client.input.KeyMap.Vk
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertTrue

class KeyMapTest {
    @Test
    fun lettersDigitsAndFunctionKeys() {
        assertEquals(WinKey('A'.code), KeyMap.map(KeyEvent.KEYCODE_A))
        assertEquals(WinKey('Z'.code), KeyMap.map(KeyEvent.KEYCODE_Z))
        assertEquals(WinKey('0'.code), KeyMap.map(KeyEvent.KEYCODE_0))
        assertEquals(WinKey('9'.code), KeyMap.map(KeyEvent.KEYCODE_9))
        assertEquals(WinKey(0x70), KeyMap.map(KeyEvent.KEYCODE_F1))
        assertEquals(WinKey(0x7B), KeyMap.map(KeyEvent.KEYCODE_F12))
    }

    @Test
    fun editingAndNavigationKeysAreExtendedWhereWindowsExpectsIt() {
        assertEquals(WinKey(Vk.BACK), KeyMap.map(KeyEvent.KEYCODE_DEL))
        assertEquals(WinKey(Vk.DELETE, true), KeyMap.map(KeyEvent.KEYCODE_FORWARD_DEL))
        assertEquals(WinKey(Vk.RETURN), KeyMap.map(KeyEvent.KEYCODE_ENTER))
        assertEquals(WinKey(Vk.ESCAPE), KeyMap.map(KeyEvent.KEYCODE_ESCAPE))
        assertEquals(WinKey(Vk.TAB), KeyMap.map(KeyEvent.KEYCODE_TAB))
        assertEquals(WinKey(Vk.SPACE), KeyMap.map(KeyEvent.KEYCODE_SPACE))
        for ((code, vk) in listOf(
            KeyEvent.KEYCODE_DPAD_UP to Vk.UP, KeyEvent.KEYCODE_DPAD_DOWN to Vk.DOWN,
            KeyEvent.KEYCODE_DPAD_LEFT to Vk.LEFT, KeyEvent.KEYCODE_DPAD_RIGHT to Vk.RIGHT,
            KeyEvent.KEYCODE_MOVE_HOME to Vk.HOME, KeyEvent.KEYCODE_MOVE_END to Vk.END,
            KeyEvent.KEYCODE_PAGE_UP to Vk.PRIOR, KeyEvent.KEYCODE_PAGE_DOWN to Vk.NEXT,
            KeyEvent.KEYCODE_INSERT to Vk.INSERT,
        )) {
            assertEquals(WinKey(vk, true), KeyMap.map(code), "keycode $code")
        }
    }

    @Test
    fun modifiersWithLeftAndRightSides() {
        assertEquals(WinKey(Vk.LSHIFT), KeyMap.map(KeyEvent.KEYCODE_SHIFT_LEFT))
        assertEquals(WinKey(Vk.RSHIFT), KeyMap.map(KeyEvent.KEYCODE_SHIFT_RIGHT))
        assertEquals(WinKey(Vk.LCONTROL), KeyMap.map(KeyEvent.KEYCODE_CTRL_LEFT))
        assertEquals(WinKey(Vk.RCONTROL, true), KeyMap.map(KeyEvent.KEYCODE_CTRL_RIGHT))
        assertEquals(WinKey(Vk.LMENU), KeyMap.map(KeyEvent.KEYCODE_ALT_LEFT))
        assertEquals(WinKey(Vk.RMENU, true), KeyMap.map(KeyEvent.KEYCODE_ALT_RIGHT))
        assertEquals(WinKey(Vk.LWIN, true), KeyMap.map(KeyEvent.KEYCODE_META_LEFT))
        assertTrue(KeyMap.isModifier(Vk.LCONTROL) && KeyMap.isModifier(Vk.LWIN))
        assertFalse(KeyMap.isModifier('A'.code))
    }

    @Test
    fun usPunctuation() {
        assertEquals(WinKey(0xBA), KeyMap.map(KeyEvent.KEYCODE_SEMICOLON))
        assertEquals(WinKey(0xBB), KeyMap.map(KeyEvent.KEYCODE_EQUALS))
        assertEquals(WinKey(0xBC), KeyMap.map(KeyEvent.KEYCODE_COMMA))
        assertEquals(WinKey(0xBD), KeyMap.map(KeyEvent.KEYCODE_MINUS))
        assertEquals(WinKey(0xBE), KeyMap.map(KeyEvent.KEYCODE_PERIOD))
        assertEquals(WinKey(0xBF), KeyMap.map(KeyEvent.KEYCODE_SLASH))
        assertEquals(WinKey(0xC0), KeyMap.map(KeyEvent.KEYCODE_GRAVE))
        assertEquals(WinKey(0xDB), KeyMap.map(KeyEvent.KEYCODE_LEFT_BRACKET))
        assertEquals(WinKey(0xDC), KeyMap.map(KeyEvent.KEYCODE_BACKSLASH))
        assertEquals(WinKey(0xDD), KeyMap.map(KeyEvent.KEYCODE_RIGHT_BRACKET))
        assertEquals(WinKey(0xDE), KeyMap.map(KeyEvent.KEYCODE_APOSTROPHE))
        assertNull(KeyMap.map(KeyEvent.KEYCODE_BACK)) // Leaves the stream instead.
        assertNull(KeyMap.map(KeyEvent.KEYCODE_VOLUME_UP))
    }
}

private class Keys : KeySink {
    val log = mutableListOf<String>()
    var previewText = ""
    override fun key(vk: Int, down: Boolean, extended: Boolean) {
        log.add("${"%02X".format(vk)}${if (down) "v" else "^"}${if (extended) "e" else ""}")
    }
    override fun text(text: String) { log.add("text:$text") }
    override fun preview(text: String) { previewText = text }
}

class KeyboardLogicTest {
    private val k = Keys()
    private val kb = KeyboardLogic(k)

    @Test
    fun rawModeSendsTextBackspacesAndMappedKeys() {
        kb.commitText("a")
        kb.deleteSurroundingText(2, 0)
        assertTrue(kb.keyEvent(KeyEvent.KEYCODE_ENTER, true))
        kb.keyEvent(KeyEvent.KEYCODE_ENTER, false)
        assertFalse(kb.keyEvent(KeyEvent.KEYCODE_BACK, true))
        assertEquals(listOf("text:a", "08v", "08^", "08v", "08^", "0Dv", "0D^"), k.log)
    }

    @Test
    fun rawModeSendsComposedTextWhenCompositionFinishes() {
        kb.setComposingText("he")
        kb.setComposingText("hello")
        assertTrue(k.log.isEmpty())
        kb.finishComposingText()
        assertEquals(listOf("text:hello"), k.log)
        assertEquals("", k.previewText) // Raw mode never shows a preview.
    }

    @Test
    fun textModePreviewsCompositionAndSendsOnCommit() {
        kb.mode = KeyboardMode.TEXT
        kb.setComposingText("世")
        assertEquals("世", k.previewText)
        assertTrue(k.log.isEmpty())
        kb.commitText("世界 👋")
        assertEquals(listOf("text:世界 👋"), k.log)
        assertEquals("", k.previewText)
        kb.setComposingText("x")
        kb.finishComposingText()
        assertEquals("text:x", k.log.last())
    }

    @Test
    fun stickyModifiersReleaseAfterTheNextKeyOrClick() {
        kb.stripKey(WinKey(Vk.LCONTROL))
        assertEquals(setOf(Vk.LCONTROL), kb.heldModifiers)
        kb.keyEvent(KeyEvent.KEYCODE_C, true)
        kb.keyEvent(KeyEvent.KEYCODE_C, false)
        assertEquals(listOf("A2v", "43v", "43^", "A2^"), k.log) // Ctrl+C, then Ctrl up.
        assertTrue(kb.heldModifiers.isEmpty())

        k.log.clear()
        kb.stripKey(WinKey(Vk.LMENU))
        kb.stripKey(WinKey(Vk.TAB)) // Alt+Tab from the strip.
        assertEquals(listOf("A4v", "09v", "09^", "A4^"), k.log)

        k.log.clear()
        kb.stripKey(WinKey(Vk.LWIN, true))
        kb.onClick()
        assertEquals(listOf("5Bve", "5B^e"), k.log)

        k.log.clear()
        kb.stripKey(WinKey(Vk.LSHIFT))
        kb.stripKey(WinKey(Vk.LSHIFT)) // Tapping it again lets go.
        assertEquals(listOf("A0v", "A0^"), k.log)
        assertTrue(kb.heldModifiers.isEmpty())
    }

    @Test
    fun aModifierKeyEventDoesNotReleaseStickyOnes() {
        kb.stripKey(WinKey(Vk.LCONTROL))
        kb.keyEvent(KeyEvent.KEYCODE_SHIFT_LEFT, true)
        kb.keyEvent(KeyEvent.KEYCODE_SHIFT_LEFT, false)
        assertEquals(setOf(Vk.LCONTROL), kb.heldModifiers) // Ctrl+Shift+... still possible.
    }
}
