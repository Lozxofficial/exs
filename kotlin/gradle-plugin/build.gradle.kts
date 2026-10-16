// The exs Gradle plugin: `plugins { id("exs.app") }` builds a Kotlin/Native
// program for exs. Written against the Kotlin Gradle plugin it applies.
import org.jetbrains.kotlin.gradle.dsl.JvmTarget
import org.jetbrains.kotlin.gradle.dsl.KotlinVersion

plugins {
    kotlin("jvm") version "2.4.21"
    `java-gradle-plugin`
}

group = "exs"
version = "0.1"

dependencies {
    implementation("org.jetbrains.kotlin:kotlin-gradle-plugin:2.4.21")
}

java {
    sourceCompatibility = JavaVersion.VERSION_17
    targetCompatibility = JavaVersion.VERSION_17
}

kotlin {
    compilerOptions {
        jvmTarget.set(JvmTarget.JVM_17)
        // Gradle runs plugins on its own (older) Kotlin standard library.
        apiVersion.set(KotlinVersion.KOTLIN_2_0)
        languageVersion.set(KotlinVersion.KOTLIN_2_0)
    }
}

gradlePlugin {
    plugins {
        create("exsApp") {
            id = "exs.app"
            implementationClass = "exs.gradle.ExsAppPlugin"
            displayName = "exs application"
            description = "Builds Kotlin/Native programs for the exs operating system"
        }
    }
}
