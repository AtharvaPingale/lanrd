package dev.lanrd.client.ui

import android.content.Context
import android.graphics.Color
import android.view.Gravity
import android.view.View
import android.util.TypedValue
import android.widget.Button
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.TextView
import com.google.android.material.button.MaterialButton
import dev.lanrd.client.R
import dev.lanrd.client.input.KeyMap.Vk
import dev.lanrd.client.input.KeyboardLogic
import dev.lanrd.client.input.KeyboardMode
import dev.lanrd.client.input.WinKey

/**
 * The stream screen's controls (PLAN.md 6.2.8, 6.2.10): a toolbar (keyboard, keyboard mode,
 * modifier strip, stats overlay, disconnect) that a labelled "Menu" button at the top right opens
 * and closes (it stays open until closed), the modifier strip, and the Text-mode preview strip.
 */
class StreamControls(
    private val context: Context,
    root: FrameLayout,
    private val logic: KeyboardLogic,
    private val keyboard: KeyboardInputView,
    private val toggleOverlay: () -> Unit,
    private val disconnect: () -> Unit,
) {
    private val toolbar = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        setBackgroundResource(R.drawable.bg_stream_toolbar)
        setPadding(dp(4), 0, dp(4), 0)
        visibility = View.GONE
    }
    private val strip = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL }
    private val stripScroll = HorizontalScrollView(context).apply {
        setBackgroundResource(R.drawable.bg_stream_panel)
        isHorizontalScrollBarEnabled = false
        visibility = View.GONE
        addView(strip)
    }
    private val preview = TextView(context).apply {
        setTextColor(Color.WHITE)
        setBackgroundResource(R.drawable.bg_stream_panel)
        setPadding(dp(14), dp(6), dp(14), dp(6))
        visibility = View.GONE
    }
    private val modifierButtons = mutableMapOf<Int, Button>()
    private var keyboardShown = false
    private var modeButton: Button? = null

    init {
        // The menu button is always there; the toolbar opens to its left.
        val menu = button("Menu ▾") {}
        menu.apply {
            setBackgroundResource(R.drawable.bg_stream_handle)
            setOnClickListener {
                val open = toolbar.visibility != View.VISIBLE
                toolbar.visibility = if (open) View.VISIBLE else View.GONE
                text = if (open) "Menu ▴" else "Menu ▾"
                contentDescription = if (open) "Close the menu" else "Open the menu"
            }
        }
        val bar = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        bar.addView(toolbar, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, dp(40)).apply { marginEnd = dp(6) })
        bar.addView(menu, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, dp(40)))
        root.addView(bar, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.END).apply {
            setMargins(dp(8), dp(8), dp(8), 0)
        })

        toolbar.addView(button("Keyboard") {
            keyboardShown = !keyboardShown
            if (keyboardShown) keyboard.show() else keyboard.hide()
        })
        val mode = button(modeLabel()) {
            keyboard.mode = if (keyboard.mode == KeyboardMode.RAW) KeyboardMode.TEXT else KeyboardMode.RAW
            modeButton?.text = modeLabel()
            preview.visibility = View.GONE
        }
        modeButton = mode
        toolbar.addView(mode)
        toolbar.addView(button("Keys") {
            stripScroll.visibility = if (stripScroll.visibility == View.VISIBLE) View.GONE else View.VISIBLE
        })
        toolbar.addView(button("Stats") { toggleOverlay() })
        toolbar.addView(button("Disconnect") { disconnect() })

        // Modifier strip (PLAN.md 6.2.10): Ctrl/Alt/Shift/Win are sticky.
        val keys = listOf(
            "Esc" to WinKey(Vk.ESCAPE), "Tab" to WinKey(Vk.TAB), "Ctrl" to WinKey(Vk.LCONTROL),
            "Alt" to WinKey(Vk.LMENU), "Shift" to WinKey(Vk.LSHIFT), "Win" to WinKey(Vk.LWIN, true),
            "←" to WinKey(Vk.LEFT, true), "↑" to WinKey(Vk.UP, true), "↓" to WinKey(Vk.DOWN, true),
            "→" to WinKey(Vk.RIGHT, true), "Del" to WinKey(Vk.DELETE, true),
            "Home" to WinKey(Vk.HOME, true), "End" to WinKey(Vk.END, true),
        )
        for ((label, key) in keys) {
            val b = button(label) {
                logic.stripKey(key)
                refreshModifiers()
            }
            if (key.vk in listOf(Vk.LCONTROL, Vk.LMENU, Vk.LSHIFT, Vk.LWIN)) modifierButtons[key.vk] = b
            strip.addView(b)
        }
        root.addView(stripScroll, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM).apply {
            setMargins(dp(8), 0, dp(8), dp(8))
        })
        root.addView(preview, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply { bottomMargin = 160 })
    }

    /** Text mode's composing text (empty hides the strip). */
    fun showPreview(text: String) {
        preview.text = text
        preview.visibility = if (text.isEmpty()) View.GONE else View.VISIBLE
    }

    /** Highlights the sticky modifiers that are held. */
    fun refreshModifiers() {
        for ((vk, b) in modifierButtons) b.alpha = if (vk in logic.heldModifiers) 1f else 0.55f
    }

    private fun modeLabel() = if (keyboard.mode == KeyboardMode.RAW) "Raw" else "Text"

    private fun dp(value: Int) = TypedValue.applyDimension(
        TypedValue.COMPLEX_UNIT_DIP, value.toFloat(), context.resources.displayMetrics,
    ).toInt()

    // Text buttons over the video: white labels, tight padding.
    private fun button(label: String, onClick: () -> Unit): MaterialButton = MaterialButton(
        context, null, androidx.appcompat.R.attr.borderlessButtonStyle,
    ).apply {
        text = label
        isAllCaps = false
        setTextColor(Color.WHITE)
        minWidth = 0
        minimumWidth = 0
        insetTop = 0
        insetBottom = 0
        setPadding(dp(12), 0, dp(12), 0)
        setOnClickListener { onClick() }
    }
}
