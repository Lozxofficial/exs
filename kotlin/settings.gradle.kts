// Kotlin programs for exs. `./gradlew installExs` builds every sample and
// copies it to ../build/kotlin-apps, where make puts it into /bin (or /apps, see rootfs/apps/.list).
pluginManagement {
    includeBuild("gradle-plugin")
    repositories {
        gradlePluginPortal()
        mavenCentral()
    }
}

dependencyResolutionManagement {
    repositories {
        mavenCentral()
    }
}

rootProject.name = "exs-kotlin"
include(":samples:hello", ":samples:ktest", ":samples:calculator")
