plugins {
    alias(libs.plugins.android.application)
}

android {
    namespace = "dev.lanrd.client"
    compileSdk = 37
    buildToolsVersion = libs.versions.buildTools.get()

    defaultConfig {
        applicationId = "dev.lanrd.client"
        minSdk = 29
        targetSdk = 37
        versionCode = 1
        versionName = "0.1.0"
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    sourceSets {
        // Cross-language vectors from tools/gen_vectors (PLAN.md 9.2); tests load them as resources.
        getByName("test").resources.directories.add("../../protocol/test-vectors")
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.appcompat)
    implementation(libs.material)
    implementation(libs.play.services.code.scanner)
    implementation(libs.kotlinx.coroutines.android)

    testImplementation(libs.junit)
    testImplementation(libs.kotlin.test.junit)
    testImplementation(libs.kotlinx.serialization.json)
}
