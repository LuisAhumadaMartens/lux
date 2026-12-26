plugins {
    alias(libs.plugins.android.library) apply false
    alias(libs.plugins.android.application) apply false
    alias(libs.plugins.abi.validator) apply false
    alias(libs.plugins.compose.compiler) apply false
    alias(libs.plugins.dokka) apply false
}

allprojects {
    group = "cat.lux"
    version = providers.gradleProperty("lux.version").get()
}
