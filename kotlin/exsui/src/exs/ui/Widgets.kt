@file:OptIn(ExperimentalForeignApi::class)

package exs.ui

import cnames.structs.ui_widget
import cnames.structs.ui_window
import exs.ui.native.*
import kotlinx.cinterop.*

@DslMarker
annotation class UiDsl

/** Holds a Kotlin callback for C; owned by the widget that uses it. */
internal class Slot {
    var fn: (() -> Unit)? = null
    val ref = StableRef.create(this)
}

internal val widgetFn = staticCFunction { _: CPointer<ui_widget>?, data: COpaquePointer? ->
    data!!.asStableRef<Slot>().get().fn?.invoke()
    Unit
}
private val widgetDestroyFn = staticCFunction { _: CPointer<ui_widget>?, data: COpaquePointer? ->
    data!!.asStableRef<Widget>().get().released()
}

/**
 * A widget. The C toolkit owns it: it goes away with its window (or with
 * [destroy]), and the Kotlin callbacks attached to it are released then.
 */
@UiDsl
open class Widget internal constructor(val handle: CPointer<ui_widget>) {
    private val refs = mutableListOf<StableRef<*>>()
    var destroyed = false
        private set

    init {
        val self = StableRef.create(this)
        refs += self
        ui_widget_on_destroy(handle, widgetDestroyFn, self.asCPointer())
    }

    /** Keeps [ref] alive until the widget is destroyed. */
    internal fun adopt(ref: StableRef<*>) {
        refs += ref
    }

    internal fun slot(fn: () -> Unit): COpaquePointer = Slot().also { it.fn = fn; adopt(it.ref) }.ref.asCPointer()

    internal fun released() {
        destroyed = true
        refs.forEach { it.dispose() }
        refs.clear()
    }

    /** Destroys the widget and its children, and removes it from its parent. */
    fun destroy() {
        if (!destroyed) ui_widget_destroy(handle)
    }

    var visible: Boolean
        get() = ui_widget_is_visible(handle)
        set(value) = ui_widget_set_visible(handle, value)

    var enabled: Boolean = true
        set(value) {
            field = value
            ui_widget_set_enabled(handle, value)
        }

    fun minSize(width: Int, height: Int) = ui_widget_set_min_size(handle, width, height)
    fun redraw() = ui_widget_redraw(handle)
    fun relayout() = ui_widget_relayout(handle)
    fun focus() = ui_widget_focus(handle)
    val width: Int get() = ui_widget_width(handle)
    val height: Int get() = ui_widget_height(handle)
}

// --- boxes and the builder functions ---------------------------------------------------------

/** Stacks children; expanding children share the space left over. */
open class Box internal constructor(handle: CPointer<ui_widget>) : Widget(handle) {
    fun <W : Widget> add(child: W, expand: Boolean = false): W {
        ui_box_add(handle, child.handle, expand)
        return child
    }

    fun clear() = ui_box_clear(handle)

    var background: Color = Color.Transparent
        set(value) {
            field = value
            ui_box_set_background(handle, value.argb)
        }

    /** In a vbox: centre children instead of stretching them across. */
    var center: Boolean = false
        set(value) {
            field = value
            ui_box_set_center(handle, value)
        }

    fun vbox(spacing: Int = 8, padding: Int = 0, expand: Boolean = false, init: VBox.() -> Unit = {}) =
        add(VBox(spacing, padding).apply(init), expand)

    fun hbox(spacing: Int = 8, padding: Int = 0, expand: Boolean = false, init: HBox.() -> Unit = {}) =
        add(HBox(spacing, padding).apply(init), expand)

    fun label(text: String, style: TextStyle = TextStyle.Normal, expand: Boolean = false, init: Label.() -> Unit = {}) =
        add(Label(text).apply { this.style = style; init() }, expand)

    fun button(text: String, primary: Boolean = false, expand: Boolean = false, onClick: (Button) -> Unit = {}) =
        add(Button(text, onClick).apply { this.primary = primary }, expand)

    fun checkbox(text: String, checked: Boolean = false, expand: Boolean = false, onChange: (CheckBox) -> Unit = {}) =
        add(CheckBox(text, checked, onChange), expand)

    fun textbox(placeholder: String = "", expand: Boolean = false, init: TextBox.() -> Unit = {}) =
        add(TextBox(placeholder).apply(init), expand)

    fun textarea(expand: Boolean = true, init: TextArea.() -> Unit = {}) = add(TextArea().apply(init), expand)

    fun list(expand: Boolean = true, init: ListView.() -> Unit = {}) = add(ListView().apply(init), expand)

    fun progress(value: Double = 0.0, expand: Boolean = false) = add(Progress().apply { this.value = value }, expand)

    fun separator() = add(Widget(ui_separator()!!))

    /** Takes the space left over, pushing its siblings apart. */
    fun spacer() = add(Widget(ui_spacer()!!), expand = true)

    fun canvas(expand: Boolean = true, init: Canvas.() -> Unit = {}, draw: Gfx.(width: Int, height: Int) -> Unit) =
        add(Canvas(draw).apply(init), expand)
}

class VBox(spacing: Int = 8, padding: Int = 0) : Box(ui_vbox(spacing, padding)!!)
class HBox(spacing: Int = 8, padding: Int = 0) : Box(ui_hbox(spacing, padding)!!)

// --- simple widgets ---------------------------------------------------------------------------

enum class TextStyle(internal val code: Int) {
    Normal(UI_TEXT_NORMAL.toInt()), Bold(UI_TEXT_BOLD.toInt()), Large(UI_TEXT_LARGE.toInt()), Small(UI_TEXT_SMALL.toInt()), Mono(UI_TEXT_MONO.toInt())
}

enum class Align(internal val code: Int) { Left(UI_ALIGN_LEFT.toInt()), Center(UI_ALIGN_CENTER.toInt()), Right(UI_ALIGN_RIGHT.toInt()) }

class Label(text: String) : Widget(ui_label(text)!!) {
    var text: String
        get() = ui_label_text(handle)?.toKString() ?: ""
        set(value) = ui_label_set_text(handle, value)
    var style: TextStyle = TextStyle.Normal
        set(value) {
            field = value
            ui_label_set_style(handle, value.code)
        }
    var align: Align = Align.Left
        set(value) {
            field = value
            ui_label_set_align(handle, value.code)
        }
    /** [Color.Transparent] means the theme's text colour. */
    var color: Color = Color.Transparent
        set(value) {
            field = value
            ui_label_set_color(handle, value.argb)
        }
    var wrap: Boolean = false
        set(value) {
            field = value
            ui_label_set_wrap(handle, value)
        }
}

class Button private constructor(slot: Slot, text: String) : Widget(ui_button(text, widgetFn, slot.ref.asCPointer())!!) {
    constructor(text: String, onClick: (Button) -> Unit = {}) : this(Slot(), text) {
        this.onClick = onClick
    }

    private val slot = slot.also { adopt(it.ref) }
    var onClick: (Button) -> Unit = {}
        set(value) {
            field = value
            slot.fn = { value(this) }
        }
    var text: String = text
        set(value) {
            field = value
            ui_button_set_text(handle, value)
        }
    /** Drawn in the accent colour: the window's main action. */
    var primary: Boolean = false
        set(value) {
            field = value
            ui_button_set_primary(handle, value)
        }
}

class CheckBox private constructor(slot: Slot, text: String, checked: Boolean) :
    Widget(ui_checkbox(text, checked, widgetFn, slot.ref.asCPointer())!!) {
    constructor(text: String, checked: Boolean = false, onChange: (CheckBox) -> Unit = {}) :
        this(Slot(), text, checked) {
        this.onChange = onChange
    }

    private val slot = slot.also { adopt(it.ref) }
    var onChange: (CheckBox) -> Unit = {}
        set(value) {
            field = value
            slot.fn = { value(this) }
        }
    var checked: Boolean
        get() = ui_checkbox_checked(handle)
        set(value) = ui_checkbox_set_checked(handle, value)
}

/** A single line of text entry. */
class TextBox(placeholder: String = "") : Widget(ui_textbox(placeholder)!!) {
    var text: String
        get() = ui_textbox_text(handle)?.toKString() ?: ""
        set(value) = ui_textbox_set_text(handle, value)

    fun onChange(block: (TextBox) -> Unit) = ui_textbox_on_change(handle, widgetFn, slot { block(this) })
    fun onEnter(block: (TextBox) -> Unit) = ui_textbox_on_enter(handle, widgetFn, slot { block(this) })
}

/** A multi-line text editor with scrolling. */
class TextArea : Widget(ui_textarea()!!) {
    var text: String
        get() = ui_textarea_text(handle)?.toKString() ?: ""
        set(value) = ui_textarea_set_text(handle, value)
    var mono: Boolean = false
        set(value) {
            field = value
            ui_textarea_set_mono(handle, value)
        }
    var readOnly: Boolean = false
        set(value) {
            field = value
            ui_textarea_set_readonly(handle, value)
        }
    var modified: Boolean
        get() = ui_textarea_modified(handle)
        set(value) = ui_textarea_set_modified(handle, value)

    /** The cursor's 1-based line and column. */
    val cursor: Pair<Int, Int>
        get() = memScoped {
            val line = alloc<IntVar>()
            val column = alloc<IntVar>()
            ui_textarea_cursor(handle, line.ptr, column.ptr)
            line.value to column.value
        }

    fun onChange(block: (TextArea) -> Unit) = ui_textarea_on_change(handle, widgetFn, slot { block(this) })
}

/** A scrolling list of rows, each with text, optional detail text and an optional icon. */
class ListView : Widget(ui_list()!!) {
    fun add(text: String, detail: String? = null): Int = ui_list_add(handle, text, detail)

    /** A letter on a coloured square, or [FOLDER] / [FILE]. */
    fun setIcon(index: Int, icon: Char, color: Color = Theme.Accent) = setIcon(index, icon.code, color)
    fun setIcon(index: Int, icon: Int, color: Color = Theme.Accent) =
        ui_list_set_icon(handle, index, icon.toUInt(), color.argb)

    fun clear() = ui_list_clear(handle)
    val count: Int get() = ui_list_count(handle)
    operator fun get(index: Int): String = ui_list_text(handle, index)?.toKString() ?: ""
    /** -1 when nothing is selected. */
    var selected: Int
        get() = ui_list_selected(handle)
        set(value) = ui_list_set_selected(handle, value)

    fun onSelect(block: (ListView) -> Unit) = ui_list_on_select(handle, widgetFn, slot { block(this) })
    /** A double click or Enter on a row. */
    fun onActivate(block: (ListView) -> Unit) = ui_list_on_activate(handle, widgetFn, slot { block(this) })

    companion object {
        const val FOLDER = UI_ICON_FOLDER
        const val FILE = UI_ICON_FILE
    }
}

class Progress : Widget(ui_progress()!!) {
    /** 0.0 to 1.0. */
    var value: Double = 0.0
        set(v) {
            field = v.coerceIn(0.0, 1.0)
            ui_progress_set(handle, field)
        }
}

// --- canvas ---------------------------------------------------------------------------------

internal class CanvasSlot(var draw: Gfx.(Int, Int) -> Unit) {
    var event: ((Event) -> Boolean)? = null
    val ref = StableRef.create(this)
}

private val drawFn = staticCFunction { _: CPointer<ui_widget>?, g: CPointer<gfx>?, w: Int, h: Int, data: COpaquePointer? ->
    val slot = data!!.asStableRef<CanvasSlot>().get()
    slot.draw(Gfx(g!!), w, h)
}
private val eventFn = staticCFunction { _: CPointer<ui_widget>?, e: CPointer<ui_event>?, data: COpaquePointer? ->
    val slot = data!!.asStableRef<CanvasSlot>().get()
    slot.event?.invoke(Event(e!!.pointed)) ?: false
}

/** A widget you draw yourself; call [redraw] when what it shows changes. */
class Canvas private constructor(private val slot: CanvasSlot) :
    Widget(ui_canvas(drawFn, eventFn, slot.ref.asCPointer())!!) {
    constructor(draw: Gfx.(width: Int, height: Int) -> Unit) : this(CanvasSlot(draw))

    init {
        adopt(slot.ref)
    }

    /** Return true when the event was used. */
    fun onEvent(block: (Event) -> Boolean) {
        slot.event = block
    }

    fun draw(block: Gfx.(width: Int, height: Int) -> Unit) {
        slot.draw = block
        redraw()
    }

    /** Lets the canvas take keyboard focus (to get key events). */
    var focusable: Boolean = false
        set(value) {
            field = value
            ui_canvas_set_focusable(handle, value)
        }
}
