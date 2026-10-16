@file:OptIn(ExperimentalForeignApi::class)

package exs.ui

import cnames.structs.ui_widget
import cnames.structs.ui_window
import exs.ui.native.*
import kotlinx.cinterop.*

private val windowDestroyFn = staticCFunction { _: CPointer<ui_window>?, data: COpaquePointer? ->
    data!!.asStableRef<Window>().get().released()
}
private val closeFn = staticCFunction { _: CPointer<ui_window>?, data: COpaquePointer? ->
    data!!.asStableRef<Window>().get().onCloseRequest?.invoke() ?: true
}
private val keyFn = staticCFunction { _: CPointer<ui_window>?, e: CPointer<ui_event>?, data: COpaquePointer? ->
    data!!.asStableRef<Window>().get().keyHandler?.invoke(Event(e!!.pointed)) ?: false
}
private val answerFn = staticCFunction { yes: Boolean, data: COpaquePointer? ->
    val ref = data!!.asStableRef<(Boolean) -> Unit>()
    val block = ref.get()
    ref.dispose()
    block(yes)
}
private val inputFn = staticCFunction { text: CPointer<ByteVar>?, data: COpaquePointer? ->
    val ref = data!!.asStableRef<(String?) -> Unit>()
    val block = ref.get()
    ref.dispose()
    block(text?.toKString())
}

/** Creates a window, builds its content with [init] and shows it. */
fun window(title: String, width: Int, height: Int, resizable: Boolean = true, init: Window.() -> Unit): Window =
    Window(title, width, height, resizable).apply {
        init()
        show()
    }

@UiDsl
class Window(title: String, width: Int, height: Int, resizable: Boolean = true, dialog: Boolean = false,
             undecorated: Boolean = false) {
    val handle: CPointer<ui_window> = ui_window_new(title, width, height,
        (if (resizable) UI_RESIZABLE else 0).toUInt() or (if (dialog) UI_DIALOG else 0).toUInt() or
            (if (undecorated) UI_UNDECORATED else 0).toUInt())!!
    private val self = StableRef.create(this)
    var destroyed = false
        private set
    internal var onCloseRequest: (() -> Boolean)? = null
    internal var keyHandler: ((Event) -> Boolean)? = null

    init {
        ui_window_on_destroy(handle, windowDestroyFn, self.asCPointer())
        ui_window_on_close(handle, closeFn, self.asCPointer())
        ui_window_on_key(handle, keyFn, self.asCPointer())
    }

    internal fun released() {
        destroyed = true
        self.dispose()
    }

    var title: String = title
        set(value) {
            field = value
            ui_window_set_title(handle, value)
        }

    /** The root widget; setting it destroys the old one. */
    var content: Widget? = null
        set(value) {
            field = value
            ui_window_set_content(handle, value?.handle)
        }

    fun vbox(spacing: Int = 8, padding: Int = 12, init: VBox.() -> Unit): VBox =
        VBox(spacing, padding).apply(init).also { content = it }

    fun hbox(spacing: Int = 8, padding: Int = 12, init: HBox.() -> Unit): HBox =
        HBox(spacing, padding).apply(init).also { content = it }

    fun show() = ui_window_show(handle)
    fun hide() = ui_window_hide(handle)
    /** Closes the window without asking [onClose]. */
    fun destroy() {
        if (!destroyed) ui_window_destroy(handle)
    }

    fun resize(width: Int, height: Int) = ui_window_resize(handle, width, height)
    val width: Int get() = ui_window_width(handle)
    val height: Int get() = ui_window_height(handle)
    fun focus(widget: Widget) = ui_window_set_focus(handle, widget.handle)
    fun cursor(cursor: Cursor) = ui_window_set_cursor(handle, cursor.code)

    /** Called when the user closes the window; return false to keep it open. */
    fun onClose(block: () -> Boolean) {
        onCloseRequest = block
    }

    /** Sees key presses before the focused widget (shortcuts); return true to stop them there. */
    fun onKey(block: (Event) -> Boolean) {
        keyHandler = block
    }

    /** A small window with a message and an OK button. */
    fun message(title: String, text: String) = ui_message(handle, title, text)

    /** Asks a yes/no question. */
    fun confirm(title: String, text: String, yes: String = "OK", onAnswer: (yes: Boolean) -> Unit) =
        ui_confirm(handle, title, text, yes, answerFn, StableRef.create(onAnswer).asCPointer())

    /** Asks for a line of text; [onResult] gets null when cancelled. */
    fun prompt(title: String, label: String, initial: String = "", onResult: (String?) -> Unit) =
        ui_prompt(handle, title, label, initial, inputFn, StableRef.create(onResult).asCPointer())
}
