package dev.lanrd.client.input

/** Where keyboard input goes: KEY and TEXT messages, and the Text-mode preview strip. */
interface KeySink {
    fun key(vk: Int, down: Boolean, extended: Boolean)
    fun text(text: String)
    fun preview(text: String) {}
}

enum class KeyboardMode { RAW, TEXT }

/**
 * The keyboard rules of PLAN.md 6.2.10, independent of Android's InputConnection so they are
 * JVM-tested:
 * - Raw mode: commitText -> TEXT; deleteSurroundingText(before, _) -> VK_BACK down/up `before`
 *   times; key events through KeyMap; text an IME composes anyway is sent when it finishes.
 * - Text mode: composing text only updates the preview; commit and finish send TEXT and clear
 *   it; backspace and keys as in Raw mode.
 * - Sticky modifiers (Ctrl, Alt, Shift, Win from the strip): tapping one sends KEY down; it is
 *   released after the next non-modifier key or click.
 */
class KeyboardLogic(private val sink: KeySink) {
    var mode = KeyboardMode.RAW
        set(value) {
            if (field != value) composing = ""
            field = value
        }

    private var composing = ""
    private val sticky = LinkedHashMap<Int, WinKey>() // vk -> how it was pressed.

    fun commitText(text: String) {
        composing = ""
        if (mode == KeyboardMode.TEXT) sink.preview("")
        if (text.isNotEmpty()) {
            sink.text(text)
            releaseSticky()
        }
    }

    fun setComposingText(text: String) {
        composing = text
        if (mode == KeyboardMode.TEXT) sink.preview(text)
    }

    fun finishComposingText() {
        val t = composing
        composing = ""
        if (mode == KeyboardMode.TEXT) sink.preview("")
        if (t.isNotEmpty()) {
            sink.text(t)
            releaseSticky()
        }
    }

    fun deleteSurroundingText(before: Int, @Suppress("UNUSED_PARAMETER") after: Int) {
        repeat(before.coerceIn(0, 1000)) {
            sink.key(KeyMap.Vk.BACK, true, false)
            sink.key(KeyMap.Vk.BACK, false, false)
        }
        if (before > 0) releaseSticky()
    }

    /** An Android key event (IME sendKeyEvent or a hardware keyboard). True if it was mapped. */
    fun keyEvent(keyCode: Int, down: Boolean): Boolean {
        val k = KeyMap.map(keyCode) ?: return false
        sink.key(k.vk, down, k.extended)
        if (!down && !KeyMap.isModifier(k.vk)) releaseSticky()
        return true
    }

    /** A modifier-strip key. Ctrl/Alt/Shift/Win toggle as sticky; others are pressed and released. */
    fun stripKey(k: WinKey) {
        if (KeyMap.isModifier(k.vk)) {
            if (sticky.remove(k.vk) != null) {
                sink.key(k.vk, false, k.extended) // Tapped again: let go.
            } else {
                sticky[k.vk] = k
                sink.key(k.vk, true, k.extended)
            }
            return
        }
        sink.key(k.vk, true, k.extended)
        sink.key(k.vk, false, k.extended)
        releaseSticky()
    }

    /** A click on the stream also releases sticky modifiers (Ctrl+click and so on). */
    fun onClick() = releaseSticky()

    val heldModifiers: Set<Int> get() = sticky.keys

    private fun releaseSticky() {
        for ((vk, k) in sticky) sink.key(vk, false, k.extended)
        sticky.clear()
    }
}
