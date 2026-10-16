// Calculator: a desktop app written in Kotlin with exs.ui.
// Click the buttons or type: digits, + - * /, Enter or = for the result,
// Backspace, Escape to clear. Each result is also printed to stdout.
import exs.ui.*

class Calculator {
    private var entry = "0"      // the number being typed
    private var acc: Double? = null
    private var op: Char? = null
    private var fresh = true     // the next digit starts a new entry
    var onChange: (String) -> Unit = {}

    val display get() = entry

    fun digit(d: Char) {
        entry = if (fresh || entry == "0") (if (d == '.') "0." else d.toString())
        else if (d == '.' && '.' in entry) entry else entry + d
        fresh = false
        onChange(entry)
    }

    fun operator(o: Char) {
        if (!fresh || acc == null) apply()
        op = o
        fresh = true
    }

    fun equals(): String {
        apply()
        op = null
        fresh = true
        return entry
    }

    fun backspace() {
        if (fresh) return
        entry = entry.dropLast(1).ifEmpty { "0" }
        onChange(entry)
    }

    fun negate() {
        if (entry == "0" || entry == "Error") return
        entry = if (entry.startsWith("-")) entry.drop(1) else "-$entry"
        fresh = false
        onChange(entry)
    }

    fun percent() {
        entry = format(entry.toDoubleOrNull()?.div(100) ?: Double.NaN)
        fresh = false
        onChange(entry)
    }

    fun clear() {
        entry = "0"; acc = null; op = null; fresh = true
        onChange(entry)
    }

    private fun apply() {
        val x = entry.toDoubleOrNull() ?: Double.NaN
        val a = acc
        val result = when {
            a == null || op == null -> x
            op == '+' -> a + x
            op == '-' -> a - x
            op == '*' -> a * x
            op == '/' -> if (x == 0.0) Double.NaN else a / x
            else -> x
        }
        acc = result
        entry = format(result)
        onChange(entry)
    }

    private fun format(v: Double): String = when {
        v.isNaN() -> "Error"
        v == v.toLong().toDouble() && kotlin.math.abs(v) < 1e15 -> v.toLong().toString()
        else -> v.toString().let { if ('E' in it) it else it.trimEnd('0').trimEnd('.') }
    }
}

fun main() = app {
    val calc = Calculator()
    lateinit var display: Label
    lateinit var history: Label

    fun press(key: Char) {
        when (key) {
            in '0'..'9', '.' -> calc.digit(key)
            '+', '-', '*', '/' -> {
                calc.operator(key)
                history.text = "${calc.display} $key"
            }
            '=' -> {
                val r = calc.equals()
                history.text = ""
                println("calculator: $r")
            }
            'C' -> {
                calc.clear()
                history.text = ""
            }
            '<' -> calc.backspace()
            '%' -> calc.percent()
            '±' -> calc.negate()
        }
    }

    window("Calculator", 300, 362) {
        vbox(spacing = 8, padding = 14) {
            history = label("", style = TextStyle.Small) {
                align = Align.Right
                color = Theme.TextSecondary
            }
            display = label("0", style = TextStyle.Large) { align = Align.Right }
            separator()
            val rows = listOf("C<%/", "789*", "456-", "123+", "0.±=")
            for (row in rows) {
                hbox(spacing = 8) {
                    for (k in row) {
                        val text = when (k) { '<' -> "←"; '*' -> "×"; '/' -> "÷"; else -> k.toString() }
                        button(text, primary = k == '=', expand = true) { press(k) }.minSize(0, 46)
                    }
                }
            }
        }
        calc.onChange = { display.text = it }
        onKey { e ->
            val c = e.char
            when {
                e.key == Key.Enter || e.key == Key.KeypadEnter || c == '=' -> press('=')
                e.key == Key.Backspace -> press('<')
                e.key == Key.Escape -> press('C')
                c != null && (c in '0'..'9' || c in "+-*/.%") -> press(c)
                else -> return@onKey false
            }
            true
        }
    }
    println("calculator: ready")
}
