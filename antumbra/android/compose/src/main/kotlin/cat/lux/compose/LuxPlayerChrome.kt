package cat.lux.compose

import android.view.accessibility.AccessibilityManager
import androidx.activity.compose.BackHandler
import androidx.activity.compose.LocalOnBackPressedDispatcherOwner
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.focusable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicText
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.State
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.LayoutDirection
import cat.lux.LuxUiIntent
import cat.lux.LuxUiLayout
import cat.lux.LuxUiPresentation
import cat.lux.LuxUiSlot
import cat.lux.core.LuxUiAdOwner
import cat.lux.core.LuxUiControl
import cat.lux.core.LuxUiModes
import cat.lux.core.LuxUiPoliteness
import cat.lux.core.LuxUiSeekBar
import cat.lux.core.LuxUiSkip
import cat.lux.designtokens.Tokens

private const val SEEK_BAR = "seek_bar"
private const val VOLUME = "volume"
private const val PRIMARY_CONTROL = "play_pause"
private val AD_CONTROLS = setOf("skip_ad", "ad_learn_more")
private const val VOLUME_TARGETS = 2
private const val FULL_TURN_DEGREES = 360f
private const val NETWORK_ERROR_GROUP = 1
private const val DECODE_ERROR_GROUP = 4
private const val ERROR_GROUP_SIZE = 1000

@Composable
public fun LuxPlayerChrome(
    state: LuxChromeState,
    captionLayout: LuxCaptionLayoutState,
    modifier: Modifier = Modifier,
    tokens: Tokens? = null,
) {
    CompositionLocalProvider(LocalCaptionBounds provides captionLayout) {
        LuxPlayerChrome(state, modifier, tokens)
    }
}

@Composable
public fun LuxPlayerChrome(
    state: LuxChromeState,
    modifier: Modifier = Modifier,
    tokens: Tokens? = null,
) {
    val modes = state.modes.value
    val style = remember(tokens, modes.layout) { LuxStyle(tokens ?: luxTokens(modes.layout)) }
    val resources = LocalResources.current
    val configuration = LocalConfiguration.current
    val strings = remember(resources, configuration) { LuxStrings(resources) }
    val context = LocalContext.current
    val focusRequester = remember { FocusRequester() }
    val keys = remember { LuxKeyHandler() }
    var keyboardNavigation by remember(modes.layout) { mutableStateOf(modes.layout == LuxUiLayout.Tv) }
    val suspended = modes.presentation == LuxUiPresentation.PictureInPicture || modes.pictureInPicture.suspended
    val menuOpen by remember(state) { derivedStateOf { state.menu.value.open } }
    val focusMissing by remember(state) { derivedStateOf { luxTelevisionFocusMissing(state) } }

    LaunchedEffect(modes.layout) {
        if (modes.layout == LuxUiLayout.Tv) {
            focusRequester.requestFocus()
        }
    }
    LaunchedEffect(state, focusMissing) {
        if (focusMissing) {
            state.send(LuxUiIntent.FocusChrome, 0, 0.0)
        }
    }
    LaunchedEffect(state, modes.chromeVisible) {
        val accessibility = context.getSystemService(AccessibilityManager::class.java)
        if (!modes.chromeVisible && accessibility?.isTouchExplorationEnabled == true) {
            state.send(LuxUiIntent.ShowControls, 0, 0.0)
        }
    }
    if (LocalOnBackPressedDispatcherOwner.current != null) {
        BackHandler(enabled = menuOpen || (modes.layout == LuxUiLayout.Tv && modes.chromeVisible)) {
            state.send(LuxUiIntent.Back, 0, 0.0)
        }
    }

    val bounds = LocalCaptionBounds.current
    val viewport =
        if (bounds == null) {
            Modifier
        } else {
            DisposableEffect(bounds) { onDispose { bounds.viewport(null) } }
            Modifier.onGloballyPositioned { bounds.viewport(it) }
        }
    CompositionLocalProvider(LocalLayoutDirection provides direction(modes.rightToLeft)) {
        Box(
            modifier =
                modifier
                    .fillMaxSize()
                    .testTag("player")
                    .then(viewport)
                    .focusRequester(focusRequester)
                    .onPreviewKeyEvent { event ->
                        keys.handle(event) { name ->
                            keyboardNavigation = true
                            state.dispatchKey(name)
                        }
                    }
                    .focusable(),
        ) {
            Box(
                modifier =
                    Modifier
                        .fillMaxSize()
                        .testTag("surface")
                        .pointerInput(state) {
                            detectTapGestures {
                                keyboardNavigation = false
                                val intent =
                                    if (state.menu.value.open) LuxUiIntent.Back else LuxUiIntent.ToggleControls
                                state.send(intent, 0, 0.0)
                            }
                        },
            )
            if (!suspended) {
                if (modes.spinner) {
                    LuxSpinner(style, strings, Modifier.align(Alignment.Center).captionObstacle())
                }
                modes.error?.let { error ->
                    LuxErrorPanel(style, strings, error.code, Modifier.align(Alignment.Center).captionObstacle())
                }
                Column(modifier = Modifier.fillMaxSize(), verticalArrangement = Arrangement.Bottom) {
                    if (menuOpen) {
                        LuxMenuPanel(
                            state,
                            style,
                            strings,
                            state.menu.value,
                            Modifier.align(Alignment.End).weight(1f, fill = false).padding(style.small),
                        )
                    }
                    if (modes.ad.active) {
                        LuxAdBand(state, style, strings, modes, keyboardNavigation)
                    }
                    AnimatedVisibility(
                        visible = modes.chromeVisible,
                        enter = fadeIn(tween(style.motionMillis)),
                        exit = fadeOut(tween(style.motionMillis)),
                    ) {
                        LuxControlBar(state, style, strings, modes, keyboardNavigation)
                    }
                }
            }
            LuxAnnouncer(state, style, strings)
        }
    }
}

private fun luxTelevisionFocusMissing(state: LuxChromeState): Boolean {
    val modes = state.modes.value
    val suspended = modes.presentation == LuxUiPresentation.PictureInPicture || modes.pictureInPicture.suspended
    if (modes.layout != LuxUiLayout.Tv || !modes.chromeVisible || suspended) {
        return false
    }
    if (state.menu.value.open || state.focus.value.target != null) {
        return false
    }
    val controls = state.controls.value.items.filter { it.visible }
    val primary = controls.firstOrNull { it.name == PRIMARY_CONTROL }
    return primary?.focusable ?: controls.any { it.focusable }
}

private fun direction(rightToLeft: Boolean): LayoutDirection =
    if (rightToLeft) LayoutDirection.Rtl else LayoutDirection.Ltr

@Composable
private fun LuxControlBar(
    state: LuxChromeState,
    style: LuxStyle,
    strings: LuxStrings,
    modes: LuxUiModes,
    keyboardNavigation: Boolean,
) {
    val controls = state.controls.value.items.filter { it.visible && it.name !in AD_CONTROLS }
    val target = if (keyboardNavigation && !state.menu.value.open) state.focus.value.target else null
    val clock = rememberPlayheadClock(state)
    val mirrored = modes.controlBarRightToLeft
    val phone = modes.layout == LuxUiLayout.Mobile
    val seek = controls.firstOrNull { it.name == SEEK_BAR }
    val row = controls.filter { it.name != SEEK_BAR && !(phone && it.name == VOLUME) }
    val (trailing, leading) = row.partition { it.slot == LuxUiSlot.Trailing }

    Column(
        modifier =
            Modifier
                .fillMaxWidth()
                .testTag("control_bar")
                .captionObstacle()
                .background(style.scrim)
                .pointerInput(Unit) { detectTapGestures {} }
                .padding(horizontal = style.medium, vertical = style.small),
    ) {
        CompositionLocalProvider(LocalLayoutDirection provides direction(mirrored)) {
            LuxTimeText(state, style, strings, clock)
            if (seek != null) {
                LuxSeekSlider(
                    state = state,
                    style = style,
                    strings = strings,
                    control = seek,
                    clock = clock,
                    mirrored = mirrored,
                    focused = target == seek.name,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(style.tight),
            ) {
                for (control in leading) {
                    LuxBarControl(state, style, strings, control, mirrored, target == control.name)
                }
                Spacer(modifier = Modifier.weight(1f))
                for (control in trailing) {
                    LuxBarControl(state, style, strings, control, mirrored, target == control.name)
                }
            }
        }
    }
}

@Composable
private fun LuxBarControl(
    state: LuxChromeState,
    style: LuxStyle,
    strings: LuxStrings,
    control: LuxUiControl,
    mirrored: Boolean,
    focused: Boolean,
) {
    if (control.name == VOLUME) {
        LuxVolumeSlider(
            state = state,
            style = style,
            strings = strings,
            control = control,
            mirrored = mirrored,
            focused = focused,
            modifier = Modifier.width(style.target * VOLUME_TARGETS),
        )
    } else {
        LuxControlButton(state, style, strings, control, focused)
    }
}

internal fun luxTimeText(
    bar: LuxUiSeekBar,
    nowUs: Long,
    strings: LuxStrings,
): String {
    val position = bar.shownPositionUs(nowUs)
    val elapsed = position - bar.window.startUs
    return when {
        bar.live && bar.atLiveEdge -> ""
        bar.live ->
            strings.text("time.behind_live", mapOf("clock" to formatClock(bar.window.endUs - position)))
        bar.durationKnown -> "${formatClock(elapsed)} / ${formatClock(bar.window.endUs - bar.window.startUs)}"
        else -> formatClock(elapsed)
    }
}

@Composable
private fun LuxTimeText(
    state: LuxChromeState,
    style: LuxStyle,
    strings: LuxStrings,
    clock: State<Long>,
) {
    val text by remember(state, strings) { derivedStateOf { luxTimeText(state.seekBar.value, clock.value, strings) } }
    BasicText(text = text, style = style.caption, modifier = Modifier.testTag("time"))
}

@Composable
private fun LuxAdBand(
    state: LuxChromeState,
    style: LuxStyle,
    strings: LuxStrings,
    modes: LuxUiModes,
    keyboardNavigation: Boolean,
) {
    val ad = modes.ad
    val entries =
        buildList {
            if (ad.owner == LuxUiAdOwner.Ui && ad.showPodPosition && ad.podSize > 0) {
                add(strings.text("ad.pod_position", mapOf("index" to ad.podIndex, "count" to ad.podSize)))
            }
            if (ad.owner == LuxUiAdOwner.Ui && ad.showCountdown && ad.skip == LuxUiSkip.Waiting) {
                add(strings.text("ad.countdown", mapOf("seconds" to ad.countdownSeconds)))
            }
        }
    val controls = state.controls.value.items.filter { it.visible && it.name in AD_CONTROLS }
    val target = if (keyboardNavigation) state.focus.value.target else null
    Row(
        modifier =
            Modifier
                .fillMaxWidth()
                .testTag("ad_band")
                .padding(horizontal = style.medium, vertical = style.tight),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(style.small),
    ) {
        for (entry in entries) {
            BasicText(text = entry, style = style.body, modifier = Modifier.captionObstacle())
        }
        Spacer(modifier = Modifier.weight(1f))
        for (control in controls) {
            LuxControlButton(state, style, strings, control, target == control.name, Modifier.captionObstacle())
        }
    }
}

@Composable
private fun LuxSpinner(
    style: LuxStyle,
    strings: LuxStrings,
    modifier: Modifier,
) {
    val icon = strings.icon("icon.spinner") ?: return
    val turning = style.spinnerMillis > 0
    val angle =
        if (turning) {
            rememberInfiniteTransition(label = "spinner").animateFloat(
                initialValue = 0f,
                targetValue = FULL_TURN_DEGREES,
                animationSpec =
                    infiniteRepeatable(tween(style.spinnerMillis, easing = LinearEasing), RepeatMode.Restart),
                label = "spinner",
            )
        } else {
            null
        }
    Image(
        painter = painterResource(icon),
        contentDescription = null,
        modifier =
            modifier
                .testTag("spinner")
                .size(style.target)
                .graphicsLayer { rotationZ = angle?.value ?: 0f },
        colorFilter = ColorFilter.tint(style.buttonForeground),
    )
}

@Composable
private fun LuxErrorPanel(
    style: LuxStyle,
    strings: LuxStrings,
    code: Int,
    modifier: Modifier,
) {
    val category =
        when (code / ERROR_GROUP_SIZE) {
            NETWORK_ERROR_GROUP -> "network"
            DECODE_ERROR_GROUP -> "decode"
            else -> "other"
        }
    Column(
        modifier =
            modifier
                .testTag("error")
                .clip(RoundedCornerShape(style.panelRadius))
                .background(style.panel)
                .padding(style.medium),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        BasicText(text = strings.text("error.title"), style = style.title)
        BasicText(text = strings.text("error.message", mapOf("category" to category, "code" to code)), style = style.body)
    }
}

@Composable
private fun LuxAnnouncer(
    state: LuxChromeState,
    style: LuxStyle,
    strings: LuxStrings,
) {
    val latest = state.announcements.value.queue.lastOrNull() ?: return
    val text = strings.text(latest.key, latest.args)
    val mode =
        if (latest.politeness == LuxUiPoliteness.Assertive) LiveRegionMode.Assertive else LiveRegionMode.Polite
    Box(
        modifier =
            Modifier
                .testTag("announcer")
                .size(style.tight)
                .semantics {
                    liveRegion = mode
                    contentDescription = text
                },
    )
}
