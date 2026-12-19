// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import java.net.URI
import java.security.MessageDigest

plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.compose)
}

android {
    namespace = "com.laminapdf.reader"
    compileSdk {
        version = release(37) { minorApiLevel = 2 }
    }
    ndkVersion = "30.0.16248370"

    defaultConfig {
        applicationId = "com.laminapdf.reader"
        minSdk = 28
        targetSdk = 36
        versionCode = 1
        versionName = "0.0.1"
        ndk { abiFilters += listOf("arm64-v8a") }
    }

    buildTypes {
        debug {
            // Native code optimised in debug builds too, so that performance work measures real code.
            externalNativeBuild { cmake { arguments += "-DCMAKE_BUILD_TYPE=RelWithDebInfo" } }
        }
        release {
            isMinifyEnabled = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "4.1.2"
        }
    }

    buildFeatures {
        compose = true
        buildConfig = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation(platform(libs.compose.bom))
    implementation(libs.compose.ui)
    implementation(libs.compose.foundation)
    implementation(libs.compose.material3)
    implementation(libs.activity.compose)
}

// Substitute fonts for text whose font a PDF does not carry: the Liberation families (SIL Open Font License
// 1.1), the same release the engine's build uses, fetched and checked here and shipped in the assets.
val fontsUrl = "https://github.com/liberationfonts/liberation-fonts/files/7261482/liberation-fonts-ttf-2.1.5.tar.gz"
val fontsSha256 = "7191c669bf38899f73a2094ed00f7b800553364f90e2637010a69c0e268f25d0"
val fontsArchive = layout.buildDirectory.file("fonts/liberation-fonts-ttf-2.1.5.tar.gz")

val downloadFonts by tasks.registering {
    outputs.file(fontsArchive)
    doLast {
        val out = fontsArchive.get().asFile
        if (!out.exists()) {
            out.parentFile.mkdirs()
            URI(fontsUrl).toURL().openStream().use { input -> out.outputStream().use { input.copyTo(it) } }
        }
        val digest = MessageDigest.getInstance("SHA-256").digest(out.readBytes())
        val hex = digest.joinToString("") { "%02x".format(it) }
        if (hex != fontsSha256) {
            out.delete()
            throw GradleException("liberation fonts: checksum $hex, expected $fontsSha256")
        }
    }
}

abstract class FontAssets : DefaultTask() {
    @get:InputFile abstract val archive: RegularFileProperty
    @get:OutputDirectory abstract val outputDir: DirectoryProperty
    @get:Inject abstract val archives: ArchiveOperations
    @get:Inject abstract val files: FileSystemOperations

    @TaskAction
    fun run() {
        files.sync {
            from(archives.tarTree(archives.gzip(archive.get().asFile))) {
                include("**/*.ttf", "**/LICENSE")
                eachFile { path = "fonts/" + name.replace("LICENSE", "LICENSE-Liberation.txt") }
                includeEmptyDirs = false
            }
            into(outputDir)
        }
    }
}

val fontAssets by tasks.registering(FontAssets::class) {
    dependsOn(downloadFonts)
    archive.set(fontsArchive)
}

androidComponents {
    onVariants { variant ->
        variant.sources.assets?.addGeneratedSourceDirectory(fontAssets, FontAssets::outputDir)
    }
}
