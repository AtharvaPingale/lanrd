// AGP 9 compiles Kotlin itself ("built-in Kotlin"), so the kotlin-android plugin is not applied.
// Putting kotlin-gradle-plugin on the build classpath selects the Kotlin version it uses
// (AGP release notes; DECISIONS.md D-012).
buildscript {
    repositories {
        google()
        mavenCentral()
    }
    dependencies {
        classpath(libs.kotlin.gradle.plugin)
    }
}

plugins {
    alias(libs.plugins.android.application) apply false
}
