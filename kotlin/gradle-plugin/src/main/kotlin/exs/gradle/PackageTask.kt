package exs.gradle

import org.gradle.api.DefaultTask
import org.gradle.api.file.RegularFileProperty
import org.gradle.api.provider.ListProperty
import org.gradle.api.provider.Property
import org.gradle.api.tasks.Input
import org.gradle.api.tasks.InputFile
import org.gradle.api.tasks.OutputFile
import org.gradle.api.tasks.TaskAction
import java.io.ByteArrayOutputStream
import java.io.OutputStream
import java.util.zip.GZIPOutputStream

/**
 * Writes an exs package (what `pkg install file.pkg` takes): a gzip-compressed
 * ustar archive holding .PKGINFO and bin/<program>, the same layout
 * tools/mkrepo.py produces.
 */
abstract class PackageExsTask : DefaultTask() {
    @get:InputFile abstract val program: RegularFileProperty
    @get:Input abstract val programName: Property<String>
    @get:Input abstract val packageName: Property<String>
    @get:Input abstract val packageVersion: Property<String>
    @get:Input abstract val packageDescription: Property<String>
    @get:Input abstract val depends: ListProperty<String>
    @get:OutputFile abstract val output: RegularFileProperty

    @TaskAction
    fun write() {
        val exe = program.get().asFile.readBytes()
        val info = buildString {
            append("name: ${packageName.get()}\n")
            append("version: ${packageVersion.get()}\n")
            append("description: ${packageDescription.get()}\n")
            append("depends: ${depends.get().joinToString(" ")}\n")
            append("size: ${exe.size}\n")
        }
        val tar = ByteArrayOutputStream()
        entry(tar, ".PKGINFO", info.toByteArray(), "644")
        entry(tar, "bin", null, "755")
        entry(tar, "bin/${programName.get()}", exe, "755")
        tar.write(ByteArray(1024)) // two empty blocks end the archive
        val out = output.get().asFile
        out.parentFile.mkdirs()
        GZIPOutputStream(out.outputStream()).use { it.write(tar.toByteArray()) }
        logger.lifecycle("exs package: $out")
    }

    private fun entry(out: OutputStream, name: String, data: ByteArray?, mode: String) {
        val h = ByteArray(512)
        fun put(off: Int, s: String) = s.toByteArray().copyInto(h, off)
        fun octal(off: Int, len: Int, v: Long) = put(off, v.toString(8).padStart(len - 1, '0'))
        put(0, name)
        put(100, mode.padStart(7, '0'))
        octal(108, 8, 0) // uid
        octal(116, 8, 0) // gid
        octal(124, 12, (data?.size ?: 0).toLong())
        octal(136, 12, 0) // mtime
        h[156] = if (data == null) '5'.code.toByte() else '0'.code.toByte()
        put(257, "ustar")
        put(263, "00")
        put(265, "root")
        put(297, "root")
        for (i in 148 until 156) h[i] = ' '.code.toByte()
        val sum = h.sumOf { it.toInt() and 0xFF }
        put(148, sum.toString(8).padStart(6, '0'))
        h[154] = 0
        out.write(h)
        if (data != null) {
            out.write(data)
            val pad = (512 - data.size % 512) % 512
            out.write(ByteArray(pad))
        }
    }
}
