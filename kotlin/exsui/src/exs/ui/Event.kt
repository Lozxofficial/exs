@file:OptIn(ExperimentalForeignApi::class)

package exs.ui

import exs.ui.native.*
import kotlinx.cinterop.*

enum class EventType { MouseDown, MouseUp, MouseMove, Wheel, Key, Enter, Leave, Focus, Blur, Resize, Other }

/** An input event, delivered to canvases and window key handlers. */
class Event internal constructor(e: ui_event) {
    val type = when (e.type) {
        UI_EVENT_MOUSE_DOWN.toInt() -> EventType.MouseDown
        UI_EVENT_MOUSE_UP.toInt() -> EventType.MouseUp
        UI_EVENT_MOUSE_MOVE.toInt() -> EventType.MouseMove
        UI_EVENT_WHEEL.toInt() -> EventType.Wheel
        UI_EVENT_KEY.toInt() -> EventType.Key
        UI_EVENT_ENTER.toInt() -> EventType.Enter
        UI_EVENT_LEAVE.toInt() -> EventType.Leave
        UI_EVENT_FOCUS.toInt() -> EventType.Focus
        UI_EVENT_BLUR.toInt() -> EventType.Blur
        UI_EVENT_RESIZE.toInt() -> EventType.Resize
        else -> EventType.Other
    }
    /** Pointer position relative to the widget. */
    val x = e.x
    val y = e.y
    /** 1 left, 2 right, 3 middle. */
    val button = e.button
    /** 2 for a double click. */
    val clicks = e.clicks
    /** Wheel notches; positive scrolls down. */
    val wheel = e.wheel
    /** The key code: compare with [Key]. */
    val key = e.key
    /** The character typed, or null for keys such as arrows. */
    val char: Char? = if (e.ch in 1u..0xFFFFu) e.ch.toInt().toChar() else null
    val mods = e.mods
    val repeat = e.repeat
    val shift get() = mods and UI_MOD_SHIFT != 0
    val ctrl get() = mods and UI_MOD_CTRL != 0
    val alt get() = mods and UI_MOD_ALT != 0
    val meta get() = mods and UI_MOD_META != 0

    override fun toString() = "Event($type x=$x y=$y button=$button key=$key char=$char mods=$mods)"
}

/** Key codes for [Event.key]. Letters and digits: [Key.letter] and [Key.digit]. */
object Key {
    const val Escape = KEY_ESC
    const val Backspace = KEY_BACKSPACE
    const val Tab = KEY_TAB
    const val Enter = KEY_ENTER
    const val KeypadEnter = KEY_KPENTER
    const val Space = KEY_SPACE
    const val Up = KEY_UP
    const val Down = KEY_DOWN
    const val Left = KEY_LEFT
    const val Right = KEY_RIGHT
    const val Home = KEY_HOME
    const val End = KEY_END
    const val PageUp = KEY_PAGEUP
    const val PageDown = KEY_PAGEDOWN
    const val Insert = KEY_INSERT
    const val Delete = KEY_DELETE
    const val F1 = KEY_F1
    const val F2 = KEY_F2
    const val F3 = KEY_F3
    const val F4 = KEY_F4
    const val F5 = KEY_F5
    const val F6 = KEY_F6
    const val F7 = KEY_F7
    const val F8 = KEY_F8
    const val F9 = KEY_F9
    const val F10 = KEY_F10
    const val F11 = KEY_F11
    const val F12 = KEY_F12

    private val letters = intArrayOf(KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K,
        KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z)
    private val digits = intArrayOf(KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9)

    /** The key code of a letter key, e.g. letter('S') for Ctrl+S. */
    fun letter(c: Char): Int = letters[c.uppercaseChar() - 'A']
    fun digit(d: Int): Int = digits[d]
}

enum class Cursor(internal val code: Int) {
    Arrow(CURSOR_ARROW.toInt()), Text(CURSOR_TEXT.toInt()), Hand(CURSOR_HAND.toInt()), Resize(CURSOR_RESIZE.toInt()), Wait(CURSOR_WAIT.toInt())
}
