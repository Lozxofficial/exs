@file:OptIn(ExperimentalForeignApi::class)

package exs.ui

import exs.ui.native.*
import kotlinx.cinterop.*

/** Drawing on a canvas. Coordinates are relative to the canvas's top-left corner. */
class Gfx internal constructor(val handle: CPointer<gfx>) {
    fun clear(color: Color) = gfx_clear(handle, color.argb)
    fun fill(x: Int, y: Int, w: Int, h: Int, color: Color) = gfx_fill(handle, x, y, w, h, color.argb)
    fun outline(x: Int, y: Int, w: Int, h: Int, color: Color) = gfx_outline(handle, x, y, w, h, color.argb)
    fun line(x0: Int, y0: Int, x1: Int, y1: Int, color: Color) = gfx_line(handle, x0, y0, x1, y1, color.argb)
    fun hline(x: Int, y: Int, w: Int, color: Color) = gfx_hline(handle, x, y, w, color.argb)
    fun vline(x: Int, y: Int, h: Int, color: Color) = gfx_vline(handle, x, y, h, color.argb)
    fun gradient(x: Int, y: Int, w: Int, h: Int, top: Color, bottom: Color) =
        gfx_gradient(handle, x, y, w, h, top.argb, bottom.argb)

    /** Rounded rectangles have anti-aliased corners of radius [r]. */
    fun roundFill(x: Int, y: Int, w: Int, h: Int, r: Int, color: Color) =
        gfx_round_fill(handle, x, y, w, h, r, color.argb)

    fun roundOutline(x: Int, y: Int, w: Int, h: Int, r: Int, color: Color) =
        gfx_round_outline(handle, x, y, w, h, r, color.argb)

    fun roundGradient(x: Int, y: Int, w: Int, h: Int, r: Int, top: Color, bottom: Color) =
        gfx_round_gradient(handle, x, y, w, h, r, top.argb, bottom.argb)

    fun circle(cx: Int, cy: Int, r: Int, color: Color) = gfx_circle_fill(handle, cx, cy, r, color.argb)

    /** A soft shadow outside the rectangle. */
    fun shadow(x: Int, y: Int, w: Int, h: Int, radius: Int, spread: Int = 8, strength: Int = 60) =
        gfx_shadow(handle, x, y, w, h, radius, spread, strength.toUInt())

    /** Draws [text] with its baseline at [y]; returns its width in pixels. */
    fun text(x: Int, y: Int, text: String, color: Color = Theme.Text, style: TextStyle = TextStyle.Normal): Int =
        gfx_text(handle, x, y, ui_font(style.code), text, color.argb)

    /** Like [text], shortened with an ellipsis to fit [maxWidth]. */
    fun textFit(x: Int, y: Int, text: String, maxWidth: Int, color: Color = Theme.Text,
                style: TextStyle = TextStyle.Normal): Int =
        gfx_text_fit(handle, x, y, ui_font(style.code), text, maxWidth, color.argb)

    /** Clips drawing inside [block] to the rectangle. */
    inline fun clip(x: Int, y: Int, w: Int, h: Int, block: Gfx.() -> Unit) {
        val old = gfx_push_clip(handle, x, y, w, h)
        try {
            block()
        } finally {
            gfx_set_clip(handle, old)
        }
    }

    companion object {
        fun textWidth(text: String, style: TextStyle = TextStyle.Normal) = gfx_text_width(ui_font(style.code), text)
        fun lineHeight(style: TextStyle = TextStyle.Normal) = gfx_line_height(ui_font(style.code))
        fun ascent(style: TextStyle = TextStyle.Normal) = ui_font(style.code)!!.pointed.ascent
    }
}
