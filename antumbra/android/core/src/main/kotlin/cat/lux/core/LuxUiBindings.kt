package cat.lux.core

internal object LuxUiNative {
    @JvmStatic external fun create(player: Long, layout: Int, rightToLeft: Boolean): Long
    @JvmStatic external fun destroy(ui: Long)
    @JvmStatic external fun dispatch(ui: Long, kind: Int, argument: Int, value: Double)
    @JvmStatic external fun dispatchKey(ui: Long, key: ByteArray): Boolean
    @JvmStatic external fun notifyPresentation(ui: Long, presentation: Int)
    @JvmStatic external fun reportPresentationAvailable(ui: Long, presentation: Int, available: Boolean)
    @JvmStatic external fun reportGamut(ui: Long, gamut: Int)
    @JvmStatic external fun reportContexts(
        ui: Long,
        scheme: Int,
        contrast: Int,
        density: Int,
        motion: Int,
        dynamicRange: Int,
    )
    @JvmStatic external fun reportAdEvent(
        ui: Long,
        type: Int,
        flags: Int,
        podPosition: Int,
        podSize: Int,
        positionSeconds: Double,
        skipOffsetSeconds: Double,
    )
    @JvmStatic external fun takeFrame(ui: Long, longs: LongArray)
    @JvmStatic external fun readSection(ui: Long, section: Int): ByteArray
    @JvmStatic external fun pollEffect(ui: Long, longs: LongArray): ByteArray?
    @JvmStatic external fun getTime(ui: Long): Long
    @JvmStatic external fun registerControl(
        ui: Long,
        name: ByteArray,
        labelKey: ByteArray,
        iconToken: ByteArray,
        slot: Int,
    ): Int
    @JvmStatic external fun updateControl(ui: Long, name: ByteArray, visible: Int, enabled: Int, pressed: Int)
}

internal interface LuxUiBindings {
    fun create(player: Long, layout: Int, rightToLeft: Boolean): Long
    fun destroy(ui: Long)
    fun dispatch(ui: Long, kind: Int, argument: Int, value: Double)
    fun dispatchKey(ui: Long, key: ByteArray): Boolean
    fun notifyPresentation(ui: Long, presentation: Int)
    fun reportPresentationAvailable(ui: Long, presentation: Int, available: Boolean)
    fun reportGamut(ui: Long, gamut: Int)
    fun reportContexts(ui: Long, scheme: Int, contrast: Int, density: Int, motion: Int, dynamicRange: Int)
    fun reportAdEvent(
        ui: Long,
        type: Int,
        flags: Int,
        podPosition: Int,
        podSize: Int,
        positionSeconds: Double,
        skipOffsetSeconds: Double,
    )
    fun takeFrame(ui: Long, longs: LongArray)
    fun readSection(ui: Long, section: Int): ByteArray
    fun pollEffect(ui: Long, longs: LongArray): ByteArray?
    fun getTime(ui: Long): Long
    fun registerControl(ui: Long, name: ByteArray, labelKey: ByteArray, iconToken: ByteArray, slot: Int): Int
    fun updateControl(ui: Long, name: ByteArray, visible: Int, enabled: Int, pressed: Int)
}

internal object NativeUiBindings : LuxUiBindings {
    override fun create(player: Long, layout: Int, rightToLeft: Boolean): Long =
        LuxUiNative.create(player, layout, rightToLeft)

    override fun destroy(ui: Long) = LuxUiNative.destroy(ui)

    override fun dispatch(ui: Long, kind: Int, argument: Int, value: Double) =
        LuxUiNative.dispatch(ui, kind, argument, value)

    override fun dispatchKey(ui: Long, key: ByteArray): Boolean = LuxUiNative.dispatchKey(ui, key)

    override fun notifyPresentation(ui: Long, presentation: Int) = LuxUiNative.notifyPresentation(ui, presentation)

    override fun reportPresentationAvailable(ui: Long, presentation: Int, available: Boolean) =
        LuxUiNative.reportPresentationAvailable(ui, presentation, available)

    override fun reportGamut(ui: Long, gamut: Int) = LuxUiNative.reportGamut(ui, gamut)

    override fun reportContexts(ui: Long, scheme: Int, contrast: Int, density: Int, motion: Int, dynamicRange: Int) =
        LuxUiNative.reportContexts(ui, scheme, contrast, density, motion, dynamicRange)

    override fun reportAdEvent(
        ui: Long,
        type: Int,
        flags: Int,
        podPosition: Int,
        podSize: Int,
        positionSeconds: Double,
        skipOffsetSeconds: Double,
    ) = LuxUiNative.reportAdEvent(ui, type, flags, podPosition, podSize, positionSeconds, skipOffsetSeconds)

    override fun takeFrame(ui: Long, longs: LongArray) = LuxUiNative.takeFrame(ui, longs)

    override fun readSection(ui: Long, section: Int): ByteArray = LuxUiNative.readSection(ui, section)

    override fun pollEffect(ui: Long, longs: LongArray): ByteArray? = LuxUiNative.pollEffect(ui, longs)

    override fun getTime(ui: Long): Long = LuxUiNative.getTime(ui)

    override fun registerControl(
        ui: Long,
        name: ByteArray,
        labelKey: ByteArray,
        iconToken: ByteArray,
        slot: Int,
    ): Int = LuxUiNative.registerControl(ui, name, labelKey, iconToken, slot)

    override fun updateControl(ui: Long, name: ByteArray, visible: Int, enabled: Int, pressed: Int) =
        LuxUiNative.updateControl(ui, name, visible, enabled, pressed)
}
