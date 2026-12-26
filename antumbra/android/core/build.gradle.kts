import kotlinx.validation.KotlinApiBuildTask
import kotlinx.validation.KotlinApiCompareTask
import org.jetbrains.kotlin.gradle.tasks.KotlinCompile

plugins {
    alias(libs.plugins.android.library)
    alias(libs.plugins.dokka)
}

base.archivesName.set("lux-core")

val repositoryRoot = rootDir.resolve("../..").canonicalFile
val generatedKotlin = layout.buildDirectory.dir("generated/lux/kotlin")

val syncGeneratedKotlin = tasks.register<Sync>("syncGeneratedKotlin") {
    from(repositoryRoot.resolve("antumbra/generated")) {
        include("Abi.kt", "ErrorCode.kt", "Settings.kt")
    }
    into(generatedKotlin)
}

android {
    namespace = "cat.lux.core"
    compileSdk = providers.gradleProperty("lux.compileSdk").get().toInt()
    ndkVersion = libs.versions.ndk.get()

    defaultConfig {
        minSdk = providers.gradleProperty("lux.minSdk").get().toInt()
        consumerProguardFiles("consumer-rules.pro")
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        ndk {
            abiFilters += providers.gradleProperty("lux.abis").get().split(",")
        }
        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DCMAKE_TOOLCHAIN_FILE=${repositoryRoot.resolve("cmake/toolchains/android-vcpkg.cmake").invariantSeparatorsPath}",
                    "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON",
                    "-DCMAKE_CXX_SCAN_FOR_MODULES=OFF",
                    "-DLUX_PORT=none",
                    "-DLUX_BUILD_TESTS=OFF",
                    "-DLUX_BUILD_UI=ON",
                    "-DLUX_BUILD_ADS=OFF",
                    "-DLUX_WARNINGS_AS_ERRORS=ON",
                    "-DVCPKG_MANIFEST_MODE=ON",
                    "-DVCPKG_APPLOCAL_DEPS=OFF",
                )
                targets += "lux_android_jni"
            }
        }
    }

    buildTypes {
        named("release") {
            externalNativeBuild {
                cmake {
                    arguments += listOf(
                        "-DANDROID_STL=c++_static",
                        "-DCMAKE_C_FLAGS_RELWITHDEBINFO=-Oz -flto -g -DNDEBUG",
                        "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-Oz -flto -g -DNDEBUG",
                    )
                }
            }
        }

        named("debug") {
            externalNativeBuild {
                cmake {
                    arguments += "-DANDROID_STL=c++_shared"
                    targets += "lux_android_capability_test"
                    targets += "lux_android_captions_test"
                    targets += "lux_android_audio_test"
                    targets += "lux_android_video_test"
                }
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = repositoryRoot.resolve("CMakeLists.txt")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    sourceSets.named("main") {
        kotlin.directories.add("build/generated/lux/kotlin")
        kotlin.directories.add(repositoryRoot.resolve("penumbra/android/java").path)
    }

    publishing {
        singleVariant("release")
    }
}

kotlin {
    explicitApi()
}

val abiRuntime = configurations.create("abiRuntime") {
    isCanBeConsumed = false
}

val apiBuild = tasks.register<KotlinApiBuildTask>("apiBuild") {
    inputClassesDirs.from(
        tasks.named<KotlinCompile>("compileReleaseKotlin").flatMap { it.destinationDirectory },
    )
    outputApiFile.set(layout.buildDirectory.file("abi/lux-core.api"))
    runtimeClasspath.from(abiRuntime)
    ignoredPackages.add("cat.lux.settings")
    ignoredPackages.add("cat.lux.port")
}

val apiCheck = tasks.register<KotlinApiCompareTask>("apiCheck") {
    projectApiFile.set(layout.projectDirectory.file("api/lux-core.api"))
    generatedApiFile.set(apiBuild.flatMap { it.outputApiFile })
}

tasks.register<Copy>("apiDump") {
    from(apiBuild.flatMap { it.outputApiFile })
    into(layout.projectDirectory.dir("api"))
}

tasks.withType<Test>().configureEach {
    val vectors = repositoryRoot.resolve("test/umbra/ui/golden")
    inputs.dir(vectors).withPathSensitivity(PathSensitivity.RELATIVE)
    systemProperty("lux.ui.golden", vectors.absolutePath)
    val mediaErrors = repositoryRoot.resolve("test/fixtures/media_error_codes.txt")
    inputs.file(mediaErrors).withPathSensitivity(PathSensitivity.RELATIVE)
    systemProperty("lux.media.errors", mediaErrors.absolutePath)
}

val referenceSources = layout.buildDirectory.dir("generated/lux/reference")

val prepareKotlinReference = tasks.register<Exec>("prepareKotlinReference") {
    commandLine(
        "python3",
        repositoryRoot.resolve("tools/android/kotlin_reference.py").path,
        "--output",
        referenceSources.get().asFile.path,
    )
    outputs.dir(referenceSources)
    outputs.upToDateWhen { false }
}

val referenceClasspath = files()

androidComponents {
    onVariants(selector().withBuildType("release")) { referenceClasspath.from(it.compileClasspath) }
}

dokka {
    moduleName.set("lux-core")
    dokkaPublications.configureEach {
        failOnWarning.set(true)
    }
    dokkaSourceSets {
        configureEach {
            suppress.set(name != "reference")
        }
        register("reference") {
            sourceRoots.from(files(referenceSources).builtBy(prepareKotlinReference))
            classpath.from(referenceClasspath)
            reportUndocumented.set(true)
            suppressGeneratedFiles.set(false)
            enableAndroidDocumentationLink.set(false)
            enableJdkDocumentationLink.set(false)
            enableKotlinStdLibDocumentationLink.set(false)
        }
    }
}

tasks.configureEach {
    if (name != syncGeneratedKotlin.name && !name.startsWith("clean")) {
        dependsOn(syncGeneratedKotlin)
    }
}

dependencies {
    api(libs.kotlinx.coroutines.android)
    api(libs.androidx.lifecycle.common)
    add(abiRuntime.name, libs.asm)
    add(abiRuntime.name, libs.asm.tree)
    add(abiRuntime.name, libs.kotlin.metadata.jvm)
    testImplementation(libs.junit)
    testImplementation(libs.kotlinx.coroutines.test)
    testImplementation(libs.androidx.lifecycle.runtime)
    androidTestImplementation(libs.androidx.lifecycle.runtime)
    androidTestImplementation(libs.androidx.test.runner)
    androidTestImplementation(libs.androidx.test.ext.junit)
    androidTestImplementation(libs.junit)
}
