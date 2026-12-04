package dev.lanrd.client.ui

import android.content.Context
import android.text.InputType
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import dev.lanrd.client.input.KeyboardLogic
import dev.lanrd.client.input.KeyboardMode

/**
 * The IME target (PLAN.md 6.2.10): a focusable view that is a text editor to the IME and hands
 * every edit to [KeyboardLogic]. Raw mode asks for a visible-password field (no composing, no
 * suggestions, so each key goes through at once); Text mode for a plain text field (emoji, CJK,
 * suggestions). restartInput applies a mode change.
 */
class KeyboardInputView(context: Context, private val logic: KeyboardLogic) : View(context) {
    init {
        isFocusable = true
        isFocusableInTouchMode = true
    }

    private val imm get() = context.getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager

    var mode: KeyboardMode
        get() = logic.mode
        set(value) {
            logic.mode = value
            imm.restartInput(this)
        }

    override fun onCheckIsTextEditor(): Boolean = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN or
            EditorInfo.IME_ACTION_NONE
        outAttrs.inputType = when (logic.mode) {
            KeyboardMode.RAW -> InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD or
                InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            KeyboardMode.TEXT -> InputType.TYPE_CLASS_TEXT
        }
        return object : BaseInputConnection(this, false) {
            override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
                logic.commitText(text.toString())
                return true
            }

            override fun setComposingText(text: CharSequence, newCursorPosition: Int): Boolean {
                logic.setComposingText(text.toString())
                return true
            }

            override fun finishComposingText(): Boolean {
                logic.finishComposingText()
                return true
            }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                logic.deleteSurroundingText(beforeLength, afterLength)
                return true
            }

            override fun sendKeyEvent(event: KeyEvent): Boolean {
                if (event.action == KeyEvent.ACTION_DOWN || event.action == KeyEvent.ACTION_UP) {
                    logic.keyEvent(event.keyCode, event.action == KeyEvent.ACTION_DOWN)
                }
                return true
            }
        }
    }

    fun show() {
        requestFocus()
        imm.showSoftInput(this, 0)
    }

    fun hide() {
        imm.hideSoftInputFromWindow(windowToken, 0)
    }
}
