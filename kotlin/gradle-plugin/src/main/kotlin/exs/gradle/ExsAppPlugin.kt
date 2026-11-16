package exs.gradle

import org.gradle.api.GradleException
import org.gradle.api.Plugin
import org.gradle.api.Project
import org.gradle.api.file.DirectoryProperty
import org.gradle.api.provider.ListProperty
import org.gradle.api.provider.Property
import org.gradle.api.tasks.Copy
import org.jetbrains.kotlin.gradle.dsl.KotlinMultiplatformExtension
import org.jetbrains.kotlin.gradle.plugin.mpp.NativeBuildType
import java.io.File

/**
 * Settings for an exs program:
 *
 *     plugins { id("exs.app") }
 *     exs {
 *         programName = "calculator"   // the command name on exs (default: the project name)
 *         ui = true                    // use exs.ui, the desktop toolkit (default: true)
 *         version = "1.0"              // for packageExs (default: the project version)
 *         description = "A calculator"
 *     }
 *
 * Sources go in src/exsMain/kotlin. `gradle installExs` builds the program and
 * copies it to build/kotlin-apps in the exs tree, where `make` picks it up
 * into /bin (/apps for a built-in app). `gradle packageExs` writes build/exs/<name>-<version>.pkg for
 * `pkg install`.
 */
abstract class ExsExtension {
    /** The exs source tree. Default: the exs.root Gradle property, $EXS_ROOT, or a parent directory. */
    abstract val root: DirectoryProperty
    abstract val programName: Property<String>
    /** The function the program starts in. */
    abstract val entryPoint: Property<String>
    /** Builds the exs.ui bindings into the program. */
    abstract val ui: Property<Boolean>
    /** Release (optimised) or debug build for installExs and packageExs. */
    abstract val release: Property<Boolean>
    /** Package version. */
    abstract val version: Property<String>
    /** One line for `pkg list` and `pkg info`. */
    abstract val description: Property<String>
    /** Packages this one needs. */
    abstract val depends: ListProperty<String>
}

class ExsAppPlugin : Plugin<Project> {
    override fun apply(project: Project) {
        project.pluginManager.apply("org.jetbrains.kotlin.multiplatform")
        val ext = project.extensions.create("exs", ExsExtension::class.java)
        ext.root.convention(project.layout.dir(project.provider { findRoot(project) }))
        ext.programName.convention(project.name)
        ext.entryPoint.convention("main")
        ext.ui.convention(true)
        ext.release.convention(true)
        ext.version.convention(project.provider {
            project.version.toString().takeIf { it != "unspecified" } ?: "1.0"
        })
        ext.description.convention(project.provider { project.description ?: "${ext.programName.get()} (Kotlin)" })
        ext.depends.convention(emptyList())

        val kotlin = project.extensions.getByType(KotlinMultiplatformExtension::class.java)
        // exs runs Linux x86-64 programs, so Kotlin/Native's linux_x64 target
        // compiles for it; only the link step is different (tools/exs-ld).
        val target = kotlin.linuxX64("exs")

        project.afterEvaluate {
            val root = ext.root.get().asFile
            val sysroot = File(root, "build/sysroot/lib")
            val linker = (project.findProperty("exs.linker") as String?) ?: File(root, "tools/exs-ld").path
            val props = listOfNotNull("linker.linux_x64=$linker", project.findProperty("exs.konanProperties") as String?)
            val konanArgs = listOf("-Xoverride-konan-properties=" + props.joinToString(";"))

            val checkSysroot = project.tasks.register("checkExsSysroot") { t ->
                t.doLast {
                    for (lib in listOf("crt0.o", "libc.a") + if (ext.ui.get()) listOf("libexsui.a") else emptyList())
                        if (!File(sysroot, lib).exists())
                            throw GradleException("$sysroot/$lib is missing: run make in $root first")
                }
            }

            if (ext.ui.get()) {
                target.compilations.getByName("main").cinterops.create("exsui") { c ->
                    c.definitionFile.set(File(root, "kotlin/exsui/exsui.def"))
                    c.includeDirs(File(root, "ui/include"))
                    c.compilerOpts("-isystem", File(root, "libc/include").path)
                    c.extraOpts("-libraryPath", sysroot.path)
                    project.tasks.named(c.interopProcessingTaskName).configure { it.dependsOn(checkSysroot) }
                }
                kotlin.sourceSets.getByName("exsMain").kotlin.srcDir(File(root, "kotlin/exsui/src"))
            }

            target.binaries.executable(listOf(NativeBuildType.DEBUG, NativeBuildType.RELEASE)) {
                baseName = ext.programName.get()
                entryPoint = ext.entryPoint.get()
                freeCompilerArgs += konanArgs
                linkTaskProvider.configure { it.dependsOn(checkSysroot) }
            }

            val buildType = if (ext.release.get()) NativeBuildType.RELEASE else NativeBuildType.DEBUG
            val exe = target.binaries.getExecutable(buildType)
            project.tasks.register("installExs", Copy::class.java) { t ->
                t.group = "exs"
                t.description = "Builds the program and copies it to build/kotlin-apps in the exs tree for make."
                t.from(exe.linkTaskProvider.map { it.outputFile })
                t.into(File(root, "build/kotlin-apps"))
                t.rename { ext.programName.get() }
                t.filePermissions { it.unix("rwxr-xr-x") }
            }
            project.tasks.register("packageExs", PackageExsTask::class.java) { t ->
                t.group = "exs"
                t.description = "Builds the program and writes an exs package for pkg install."
                t.dependsOn(exe.linkTaskProvider)
                t.program.set(project.layout.file(exe.linkTaskProvider.flatMap { it.outputFile }))
                t.programName.set(ext.programName)
                t.packageName.set(ext.programName)
                t.packageVersion.set(ext.version)
                t.packageDescription.set(ext.description)
                t.depends.set(ext.depends)
                t.output.set(project.layout.buildDirectory.file(
                    ext.programName.zip(ext.version) { n, v -> "exs/$n-$v.pkg" }))
            }
        }
    }

    private fun findRoot(project: Project): File {
        (project.findProperty("exs.root") as String?)?.let { return project.file(it) }
        System.getenv("EXS_ROOT")?.let { return File(it) }
        var dir: File? = project.projectDir
        while (dir != null) {
            if (File(dir, "ui/include/exsui.h").exists() && File(dir, "tools/exs-ld").exists()) return dir
            dir = dir.parentFile
        }
        throw GradleException("Cannot find the exs source tree: set exs.root in gradle.properties or EXS_ROOT")
    }
}
