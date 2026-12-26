package cat.lux.core

public enum class LuxThemeSeverity { Warning, Error }

public enum class LuxThemeOperation { Registration, Selection }

public data class LuxThemeDiagnostic(
    val severity: LuxThemeSeverity,
    val rule: String,
    val file: String,
    val member: String,
    val message: String,
)

public data class LuxThemeReport(
    val operation: LuxThemeOperation,
    val registered: Boolean?,
    val version: String?,
    val applied: Boolean,
    val id: String,
    val diagnostics: List<LuxThemeDiagnostic>,
)

internal interface LuxThemeBindings {
    fun registerTheme(handle: Long, bundle: ByteArray, digest: ByteArray?, flags: Int)
    fun themeReport(handle: Long): ByteArray?
}

internal object LuxThemeNative {
    @JvmStatic external fun register(player: Long, bundle: ByteArray, digest: ByteArray?, flags: Int)
    @JvmStatic external fun readReport(player: Long): ByteArray?
}

internal object NativeThemeBindings : LuxThemeBindings {
    override fun registerTheme(handle: Long, bundle: ByteArray, digest: ByteArray?, flags: Int) =
        LuxThemeNative.register(handle, bundle, digest, flags)

    override fun themeReport(handle: Long): ByteArray? = LuxThemeNative.readReport(handle)
}

internal object LuxThemeDecoder {
    fun report(json: Any?): LuxThemeReport {
        val report = json as Map<*, *>
        return LuxThemeReport(
            operation =
                when (report["operation"]) {
                    "registration" -> LuxThemeOperation.Registration
                    else -> LuxThemeOperation.Selection
                },
            registered = report["registered"] as Boolean?,
            version = report["version"] as String?,
            applied = report["applied"] as Boolean,
            id = report["id"] as String,
            diagnostics = (report["diagnostics"] as List<*>).map { diagnostic(it as Map<*, *>) },
        )
    }

    private fun diagnostic(entry: Map<*, *>): LuxThemeDiagnostic =
        LuxThemeDiagnostic(
            severity = if (entry["severity"] == "warning") LuxThemeSeverity.Warning else LuxThemeSeverity.Error,
            rule = entry["rule"] as String,
            file = entry["file"] as String,
            member = entry["member"] as String,
            message = entry["message"] as String,
        )
}
