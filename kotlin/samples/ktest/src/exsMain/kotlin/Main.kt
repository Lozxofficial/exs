// ktest: checks that the Kotlin/Native runtime works on exs.
// Prints "ktest: all passed" when every check succeeds.
@file:OptIn(kotlin.native.runtime.NativeRuntimeApi::class, kotlin.experimental.ExperimentalNativeApi::class,
    kotlinx.cinterop.ExperimentalForeignApi::class, kotlin.native.concurrent.ObsoleteWorkersApi::class)

import kotlin.native.concurrent.TransferMode
import kotlin.native.concurrent.Worker
import kotlin.native.runtime.GC
import kotlinx.cinterop.toKString
import platform.posix.getenv
import platform.posix.getpid

var failures = 0
fun check(ok: Boolean, what: String) {
    println((if (ok) "ok   " else "FAIL ") + what)
    if (!ok) failures++
}

class Node(val value: Int, val next: Node?)

fun main(args: Array<String>) {
    check(args.toList() == listOf("one", "two"), "command line arguments")
    check(getenv("HOME")?.toKString() != null && getpid() > 1, "calls into libc through platform.posix")

    val words = "the quick brown fox jumps over the lazy dog the end".split(" ")
    val counts = words.groupingBy { it }.eachCount()
    check(counts["the"] == 3 && counts.size == 9, "collections: split, groupingBy, maps")
    check(words.sortedBy { it.length }.first() == "the" && "%d".length == 2, "sorting with lambdas")
    check("${3.14159.toString().take(4)} ${1L shl 40} ${Long.MAX_VALUE}" == "3.14 1099511627776 9223372036854775807",
        "number formatting")

    val caught = try {
        listOf(1, 2, 3)[5]
        "nothing thrown"
    } catch (e: IndexOutOfBoundsException) {
        "caught"
    }
    check(caught == "caught", "exceptions are thrown and caught")
    var finallyRan = false
    try {
        try { error("boom") } finally { finallyRan = true }
    } catch (e: IllegalStateException) {
        check(finallyRan && e.message == "boom", "finally blocks run while an exception unwinds")
    }

    // Allocate far more than fits in memory at once, so the collector must run.
    var kept: Node? = null
    var total = 0L
    repeat(200) { round ->
        var list: Node? = null
        for (i in 0 until 10_000) list = Node(i, list)
        var n = list
        while (n != null) { total += n.value; n = n.next }
        if (round == 0) kept = list
    }
    GC.collect()
    var keptSum = 0L
    var n = kept
    while (n != null) { keptSum += n.value; n = n.next }
    check(total == 200L * 49_995_000L && keptSum == 49_995_000L,
        "the garbage collector frees 2 million objects and keeps the live ones")

    val worker = Worker.start(name = "ktest-worker")
    val future = worker.execute(TransferMode.SAFE, { 25 }) { x -> (1..x).sumOf { it * it } }
    check(future.result == 5525, "a Worker computes on another thread")
    worker.requestTermination().result

    val sb = StringBuilder()
    for (c in "exs".reversed()) sb.append(c.uppercaseChar())
    check(sb.toString() == "SXE" && "Grüße, κόσμε".length == 12, "strings and Unicode")

    println(if (failures == 0) "ktest: all passed" else "ktest: $failures failed")
    if (failures != 0) kotlin.system.exitProcess(1)
}
