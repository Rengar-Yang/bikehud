plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.bikehud.nav"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.bikehud.nav"
        minSdk = 26
        targetSdk = 34
        versionCode = 15
        versionName = "2.12"
        ndk {
            abiFilters += listOf("armeabi-v7a", "arm64-v8a")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    implementation("androidx.core:core-ktx:1.12.0")
    implementation("androidx.appcompat:appcompat:1.6.1")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.7.3")
    implementation("com.amap.api:3dmap:10.0.600")
    implementation("io.github.jaredmdobson:concentus:1.0.2")
}
