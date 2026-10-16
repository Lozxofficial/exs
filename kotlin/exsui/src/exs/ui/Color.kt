@file:OptIn(kotlinx.cinterop.ExperimentalForeignApi::class)

package exs.ui

/** A 0xAARRGGBB colour, as the toolkit draws them. */
value class Color(val argb: UInt) {
    val alpha: Int get() = (argb shr 24).toInt()
    fun withAlpha(alpha: Int) = Color((argb and 0xFFFFFFu) or (alpha.toUInt() shl 24))
    fun lighten(amount: Int) = Color(exs.ui.native.gfx_lighten(argb, amount))
    fun mix(other: Color, t: Double) = Color(exs.ui.native.gfx_mix(argb, other.argb, (t.coerceIn(0.0, 1.0) * 255).toUInt()))

    companion object {
        /** An opaque colour from 0xRRGGBB. */
        fun hex(rgb: Int) = Color(0xFF000000u or rgb.toUInt())
        fun rgb(r: Int, g: Int, b: Int) = hex((r shl 16) or (g shl 8) or b)
        fun rgba(r: Int, g: Int, b: Int, a: Int) = Color(((a shl 24) or (r shl 16) or (g shl 8) or b).toUInt())
        val Transparent = Color(0u)
        val White = hex(0xFFFFFF)
        val Black = hex(0x000000)
    }
}

/** The toolkit's own colours. */
object Theme {
    val Background = Color.hex(0xF5F6F8)
    val Surface = Color.hex(0xFFFFFF)
    val Text = Color.hex(0x1F2430)
    val TextSecondary = Color.hex(0x6B7280)
    val Border = Color.hex(0xD5DAE1)
    val Accent = Color.hex(0x3B82F6)
    val AccentDark = Color.hex(0x2563EB)
    val Selection = Color.hex(0xDBEAFE)
}
