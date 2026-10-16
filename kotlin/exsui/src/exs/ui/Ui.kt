// exs.ui: Kotlin for the exs UI toolkit.
//
//     fun main() = app {
//         window("Hello", 320, 160) {
//             vbox(spacing = 8, padding = 16) {
//                 label("Hello, exs!")
//                 button("Quit") { Ui.quit() }
//             }
//         }
//     }
//
// Like the C toolkit underneath, everything here runs on one thread: the one
// that called app() (or Ui.run()).
@file:OptIn(ExperimentalForeignApi::class)

package exs.ui

import exs.ui.native.*
import kotlinx.cinterop.*
import platform.posix.free
import kotlin.system.exitProcess

/** Connects to the desktop, runs [block] to build the windows, then runs the event loop. */
fun app(block: () -> Unit) {
    if (!Ui.init()) {
        println("This program needs the desktop: start it from a terminal inside exsd.")
        exitProcess(1)
    }
    block()
    Ui.run()
}

object Ui {
    /** Connects to the display server; false when there is no desktop. */
    fun init(): Boolean = ui_init() == 0

    /** Runs until [quit] is called or the last window closes. */
    fun run() = ui_run()

    fun quit() = ui_quit()

    val screenWidth: Int get() = ui_screen_width()
    val screenHeight: Int get() = ui_screen_height()

    /** Runs [block] after [ms] milliseconds, and again every [ms] if [repeat]. */
    fun timer(ms: Int, repeat: Boolean = false, block: () -> Unit): Timer = Timer(ms, repeat, block)

    private val watches = mutableMapOf<Int, StableRef<(Int) -> Unit>>()

    /** Calls [block] whenever [fd] is readable (or hung up). */
    fun watch(fd: Int, block: (fd: Int) -> Unit) {
        unwatch(fd)
        val ref = StableRef.create(block)
        watches[fd] = ref
        ui_watch_fd(fd, fdFn, ref.asCPointer())
    }

    fun unwatch(fd: Int) {
        watches.remove(fd)?.let {
            ui_unwatch_fd(fd)
            it.dispose()
        }
    }

    var clipboard: String
        get() {
            val p = ui_clipboard_get() ?: return ""
            return p.toKString().also { free(p) }
        }
        set(value) = ui_clipboard_set(value)

    /** Asks the desktop to run a shell command, as the launcher does. */
    fun launch(command: String) = ui_launch(command)
}

class Timer internal constructor(ms: Int, private val repeat: Boolean, private val block: () -> Unit) {
    private val ref = StableRef.create(this)
    private var id = ui_timer_add(ms, repeat, timerFn, ref.asCPointer())
    var active = true
        private set

    internal fun fire() {
        if (!repeat) release()
        block()
    }

    fun cancel() {
        if (!active) return
        ui_timer_remove(id)
        release()
    }

    private fun release() {
        active = false
        ref.dispose()
    }
}

private val timerFn = staticCFunction { data: COpaquePointer? -> data!!.asStableRef<Timer>().get().fire() }
private val fdFn = staticCFunction { fd: Int, data: COpaquePointer? ->
    data!!.asStableRef<(Int) -> Unit>().get().invoke(fd)
}
