import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

// The key of the versions for the public is outside the repository. Without it they are signed with the debug key of this computer.
val keys = File(System.getenv("LIZARD_KEYS") ?: "${System.getProperty("user.home")}/.android-keys", "lizard.properties")
    .takeIf { it.exists() }?.let { file -> Properties().apply { file.inputStream().use(::load) } }

android {
    namespace = "org.lizardapps.sdr"
    compileSdk {
        version = release(37) { minorApiLevel = 2 }
    }
    buildToolsVersion = "37.0.0"
    ndkVersion = "29.0.14206865"
    defaultConfig {
        applicationId = "org.lizardapps.sdr"
        minSdk = 29
        targetSdk = 36
        versionCode = 6
        versionName = "0.6.0-personal"
        applicationIdSuffix = ".personal"          // installs next to the ordinary version
        testInstrumentationRunner = "org.lizardapps.sdr.Runner"
        ndk { abiFilters += "arm64-v8a" }
    }
    signingConfigs {
        if (keys != null) create("public") {
            storeFile = File(keys.getProperty("storeFile"))
            storePassword = keys.getProperty("storePassword")
            keyAlias = "lizard"
            keyPassword = storePassword
        }
    }
    buildTypes { release { signingConfig = signingConfigs.getByName(if (keys != null) "public" else "debug") } }
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "4.1.2"
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    buildFeatures { compose = true }
}

dependencies {
    implementation(platform("androidx.compose:compose-bom:2026.12.00"))
    implementation("androidx.compose.material3:material3")
    implementation("androidx.activity:activity-compose:1.12.0")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.10.0")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")
    androidTestImplementation(platform("androidx.compose:compose-bom:2026.12.00"))
    androidTestImplementation("androidx.compose.ui:ui-test-junit4")
    androidTestImplementation("androidx.test:runner:1.7.0")           // for the runner of our own
    debugImplementation("androidx.compose.ui:ui-test-manifest")
}
