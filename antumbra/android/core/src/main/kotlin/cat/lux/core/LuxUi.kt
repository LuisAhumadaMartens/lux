package cat.lux.core

import cat.lux.LuxUiAdEvent
import cat.lux.LuxUiAdFlag
import cat.lux.LuxUiContrast
import cat.lux.LuxUiDensity
import cat.lux.LuxUiDynamicRange
import cat.lux.LuxUiEffect
import cat.lux.LuxUiGamut
import cat.lux.LuxUiIntent
import cat.lux.LuxUiLayout
import cat.lux.LuxUiMotion
import cat.lux.LuxUiPresentation
import cat.lux.LuxUiScheme
import cat.lux.LuxUiSection
import cat.lux.LuxUiSlot
import cat.lux.LuxUiTriState
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow

public data class LuxUiContexts
    @JvmOverloads
    constructor(
        val scheme: LuxUiScheme = LuxUiScheme.Dark,
        val contrast: LuxUiContrast = LuxUiContrast.Standard,
        val density: LuxUiDensity = LuxUiDensity.Phone,
        val motion: LuxUiMotion = LuxUiMotion.Full,
        val dynamicRange: LuxUiDynamicRange = LuxUiDynamicRange.Sdr,
    )

public data class LuxUiProviderAdEvent
    @JvmOverloads
    constructor(
        val type: LuxUiAdEvent,
        val flags: Set<LuxUiAdFlag> = emptySet(),
        val podPosition: Int = 0,
        val podSize: Int = 1,
        val positionSeconds: Double = Double.NaN,
        val skipOffsetSeconds: Double = Double.NaN,
    )

public data class LuxUiHostEffect(
    val kind: LuxUiEffect,
    val sequence: Long,
    val presentation: LuxUiPresentation,
    val enabled: Boolean,
    val text: String,
)

public fun interface LuxUiEffectListener {
    public fun onEffect(effect: LuxUiHostEffect)
}

public class LuxUi internal constructor(
    private val player: LuxPlayer,
    private val bindings: LuxUiBindings,
    layout: LuxUiLayout,
    rightToLeft: Boolean,
    private val nanoTime: () -> Long,
) : AutoCloseable {
    @JvmOverloads
    public constructor(
        player: LuxPlayer,
        layout: LuxUiLayout = LuxUiLayout.Mobile,
        rightToLeft: Boolean = false,
    ) : this(player, NativeUiBindings, layout, rightToLeft, System::nanoTime)

    private val frame = LongArray(FRAME_LONG_COUNT)
    private val effectLongs = LongArray(EFFECT_LONG_COUNT)
    private var handle: Long = bindings.create(player.nativeHandle, layout.value.toInt(), rightToLeft)
    private var updating = false
    private var stale = false
    private val clockOffsetUs: Long

    public var listener: LuxUiEffectListener? = null

    private val mutableControls: MutableStateFlow<LuxUiControls>
    private val mutableMenu: MutableStateFlow<LuxUiMenu>
    private val mutableSeekBar: MutableStateFlow<LuxUiSeekBar>
    private val mutableFocus: MutableStateFlow<LuxUiFocus>
    private val mutableAnnouncements: MutableStateFlow<LuxUiAnnouncements>
    private val mutableModes: MutableStateFlow<LuxUiModes>
    private val mutableEffects = MutableSharedFlow<LuxUiHostEffect>(extraBufferCapacity = Int.MAX_VALUE)

    init {
        try {
            clockOffsetUs = bindings.getTime(handle) - nanoTime() / NANOS_PER_MICRO
            bindings.takeFrame(handle, frame)
            mutableControls = MutableStateFlow(LuxUiDecoder.controls(read(LuxUiSection.Controls)))
            mutableMenu = MutableStateFlow(LuxUiDecoder.menu(read(LuxUiSection.Menu)))
            mutableSeekBar = MutableStateFlow(LuxUiDecoder.seekBar(read(LuxUiSection.SeekBar)))
            mutableFocus = MutableStateFlow(LuxUiDecoder.focus(read(LuxUiSection.Focus)))
            mutableAnnouncements = MutableStateFlow(LuxUiDecoder.announcements(read(LuxUiSection.Announcements)))
            mutableModes = MutableStateFlow(LuxUiDecoder.modes(read(LuxUiSection.Modes)))
        } catch (failure: Throwable) {
            bindings.destroy(handle)
            throw failure
        }
        player.ui = this
    }

    public val controls: StateFlow<LuxUiControls> = mutableControls.asStateFlow()

    public val menu: StateFlow<LuxUiMenu> = mutableMenu.asStateFlow()

    public val seekBar: StateFlow<LuxUiSeekBar> = mutableSeekBar.asStateFlow()

    public val focus: StateFlow<LuxUiFocus> = mutableFocus.asStateFlow()

    public val announcements: StateFlow<LuxUiAnnouncements> = mutableAnnouncements.asStateFlow()

    public val modes: StateFlow<LuxUiModes> = mutableModes.asStateFlow()

    public val effects: SharedFlow<LuxUiHostEffect> = mutableEffects.asSharedFlow()

    public val isClosed: Boolean
        get() = handle == 0L

    @JvmOverloads
    public fun send(intent: LuxUiIntent, argument: Int = 0, value: Double = 0.0) {
        val wasPlaying = !player.paused
        bindings.dispatch(live(), intent.value.toInt(), argument, value)
        if (intent == LuxUiIntent.Pause || wasPlaying && player.paused) {
            player.countPauseRequest()
        }
        update()
    }

    public fun dispatchKey(key: String): Boolean {
        val wasPlaying = !player.paused
        val handled = bindings.dispatchKey(live(), key.utf8())
        if (handled && (key == PAUSE_KEY || wasPlaying && player.paused)) {
            player.countPauseRequest()
        }
        update()
        return handled
    }

    public fun notifyPresentation(presentation: LuxUiPresentation) {
        bindings.notifyPresentation(live(), presentation.value.toInt())
        update()
    }

    public fun reportPresentationAvailable(presentation: LuxUiPresentation, available: Boolean) {
        val ui = live()
        require(presentation != LuxUiPresentation.Inline) { "Inline presentation is always available" }
        bindings.reportPresentationAvailable(ui, presentation.value.toInt(), available)
        update()
    }

    public fun reportGamut(gamut: LuxUiGamut) {
        bindings.reportGamut(live(), gamut.value.toInt())
        update()
    }

    public fun reportContexts(contexts: LuxUiContexts) {
        bindings.reportContexts(
            live(),
            contexts.scheme.value.toInt(),
            contexts.contrast.value.toInt(),
            contexts.density.value.toInt(),
            contexts.motion.value.toInt(),
            contexts.dynamicRange.value.toInt(),
        )
        update()
    }

    public fun reportAdEvent(event: LuxUiProviderAdEvent) {
        require(event.podPosition >= 0) { "podPosition must not be negative" }
        require(event.podSize >= 0) { "podSize must not be negative" }
        bindings.reportAdEvent(
            live(),
            event.type.value.toInt(),
            event.flags.fold(0) { bits, flag -> bits or flag.value.toInt() },
            event.podPosition,
            event.podSize,
            event.positionSeconds,
            event.skipOffsetSeconds,
        )
        update()
    }

    public fun nowUs(): Long = nanoTime() / NANOS_PER_MICRO + clockOffsetUs

    @JvmOverloads
    public fun registerControl(
        name: String,
        labelKey: String = "",
        iconToken: String = "",
        slot: LuxUiSlot = LuxUiSlot.Trailing,
    ): Int {
        val controlId =
            bindings.registerControl(live(), name.utf8(), labelKey.utf8(), iconToken.utf8(), slot.value.toInt())
        update()
        return controlId
    }

    @JvmOverloads
    public fun updateControl(
        name: String,
        visible: Boolean? = null,
        enabled: Boolean? = null,
        pressed: Boolean? = null,
    ) {
        bindings.updateControl(live(), name.utf8(), triState(visible), triState(enabled), triState(pressed))
        update()
    }

    override fun close() {
        val closing = handle
        if (closing == 0L) {
            return
        }
        bindings.destroy(closing)
        release()
    }

    internal fun release() {
        handle = 0
        listener = null
        if (player.ui === this) {
            player.ui = null
        }
    }

    internal fun update() {
        if (updating) {
            stale = true
            return
        }
        updating = true
        try {
            do {
                stale = false
                publishFrame()
                drainEffects()
            } while (stale && handle != 0L)
        } finally {
            updating = false
        }
    }

    private fun publishFrame() {
        if (handle == 0L) {
            return
        }
        bindings.takeFrame(handle, frame)
        val changed = frame[0].toInt()
        if (changed == 0) {
            return
        }
        val controls = changedSection(changed, LuxUiSection.Controls)?.let { LuxUiDecoder.controls(it) }
        val menu = changedSection(changed, LuxUiSection.Menu)?.let { LuxUiDecoder.menu(it) }
        val seekBar = changedSection(changed, LuxUiSection.SeekBar)?.let { LuxUiDecoder.seekBar(it) }
        val focus = changedSection(changed, LuxUiSection.Focus)?.let { LuxUiDecoder.focus(it) }
        val announcements =
            changedSection(changed, LuxUiSection.Announcements)?.let { LuxUiDecoder.announcements(it) }
        val modes = changedSection(changed, LuxUiSection.Modes)?.let { LuxUiDecoder.modes(it) }
        controls?.let { mutableControls.value = it }
        menu?.let { mutableMenu.value = it }
        seekBar?.let { mutableSeekBar.value = it }
        focus?.let { mutableFocus.value = it }
        announcements?.let { mutableAnnouncements.value = it }
        modes?.let { mutableModes.value = it }
    }

    private fun changedSection(changed: Int, section: LuxUiSection): Any? =
        if (changed and (1 shl section.value.toInt()) != 0) read(section) else null

    private fun read(section: LuxUiSection): Any? =
        LuxUiJson.parse(bindings.readSection(handle, section.value.toInt()).text())

    private fun drainEffects() {
        while (handle != 0L) {
            val text = bindings.pollEffect(handle, effectLongs) ?: return
            val kind = LuxUiEffect.entries.firstOrNull { it.value == effectLongs[0].toUInt() } ?: continue
            val presentation =
                LuxUiPresentation.entries.firstOrNull { it.value == effectLongs[2].toUInt() }
                    ?: LuxUiPresentation.Inline
            val effect = LuxUiHostEffect(kind, effectLongs[1], presentation, effectLongs[3] != 0L, text.text())
            mutableEffects.tryEmit(effect)
            listener?.onEffect(effect)
        }
    }

    private fun triState(value: Boolean?): Int =
        when (value) {
            null -> LuxUiTriState.Unchanged
            true -> LuxUiTriState.On
            else -> LuxUiTriState.Off
        }.value.toInt()

    private fun live(): Long {
        check(handle != 0L) { "The LuxUi is closed" }
        return handle
    }

    private companion object {
        private const val FRAME_LONG_COUNT = 8
        private const val EFFECT_LONG_COUNT = 4
        private const val NANOS_PER_MICRO = 1000L
        private const val PAUSE_KEY = "MediaPause"
    }
}
