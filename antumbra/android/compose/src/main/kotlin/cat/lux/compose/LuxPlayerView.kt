package cat.lux.compose

import android.content.Context
import android.util.AttributeSet
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.AbstractComposeView
import androidx.compose.ui.viewinterop.AndroidView
import cat.lux.LuxUiPresentation
import cat.lux.core.LuxUi
import cat.lux.designtokens.Tokens

@Composable
public fun LuxPlayerView(
    ui: LuxUi,
    modifier: Modifier = Modifier,
    tokens: Tokens? = null,
    onSurface: ((Surface?) -> Unit)? = null,
) {
    PlayerViewContent(ui, modifier, tokens, onSurface, null)
}

@Composable
public fun LuxPlayerView(
    ui: LuxUi,
    captions: @Composable BoxScope.(LuxCaptionLayoutState) -> Unit,
    modifier: Modifier = Modifier,
    tokens: Tokens? = null,
    onSurface: ((Surface?) -> Unit)? = null,
) {
    PlayerViewContent(ui, modifier, tokens, onSurface, captions)
}

@Composable
private fun PlayerViewContent(
    ui: LuxUi,
    modifier: Modifier,
    tokens: Tokens?,
    onSurface: ((Surface?) -> Unit)?,
    captions: (@Composable BoxScope.(LuxCaptionLayoutState) -> Unit)?,
) {
    val state = rememberLuxChromeState(ui)
    LuxPictureInPictureReport(ui)
    Box(modifier = modifier) {
        if (onSurface != null) {
            key(ui) {
                LuxVideoSurface(onSurface, Modifier.fillMaxSize())
            }
        }
        if (captions == null) {
            LuxPlayerChrome(state, Modifier.fillMaxSize(), tokens)
        } else {
            val layout = remember(ui) { LuxCaptionLayoutState() }
            val modes = state.modes.value
            if (!modes.pictureInPicture.suspended && modes.presentation != LuxUiPresentation.PictureInPicture) {
                captions(layout)
            }
            LuxPlayerChrome(state, layout, Modifier.fillMaxSize(), tokens)
        }
    }
}

@Composable
public fun LuxVideoSurface(
    onSurface: (Surface?) -> Unit,
    modifier: Modifier = Modifier,
) {
    val listener by rememberUpdatedState(onSurface)
    AndroidView(
        factory = { context ->
            SurfaceView(context).apply {
                holder.addCallback(
                    object : SurfaceHolder.Callback {
                        override fun surfaceCreated(holder: SurfaceHolder) {
                            listener(holder.surface)
                        }

                        override fun surfaceChanged(
                            holder: SurfaceHolder,
                            format: Int,
                            width: Int,
                            height: Int,
                        ) = Unit

                        override fun surfaceDestroyed(holder: SurfaceHolder) {
                            listener(null)
                        }
                    },
                )
            }
        },
        modifier = modifier,
    )
}

public class LuxPlayerComposeView
    @JvmOverloads
    constructor(
        context: Context,
        attributes: AttributeSet? = null,
    ) : AbstractComposeView(context, attributes) {
        public var ui: LuxUi? by mutableStateOf(null)

        public var tokens: Tokens? by mutableStateOf(null)

        public var onSurface: ((Surface?) -> Unit)? by mutableStateOf(null)

        @Composable
        override fun Content() {
            ui?.let { LuxPlayerView(it, tokens = tokens, onSurface = onSurface) }
        }
    }
