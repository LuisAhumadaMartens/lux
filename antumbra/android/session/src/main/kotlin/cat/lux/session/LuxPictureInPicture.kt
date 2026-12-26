package cat.lux.session

import android.app.Activity
import android.app.PictureInPictureParams
import android.content.pm.PackageManager
import android.graphics.Rect
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.util.Rational
import android.view.View
import cat.lux.core.LuxPlayer
import cat.lux.settings.LuxSettings
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.android.asCoroutineDispatcher
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch

public class LuxPictureInPicture internal constructor(
    private val activity: Activity,
    private val target: SessionTarget,
    looper: Looper,
) : AutoCloseable {
    public constructor(activity: Activity, player: LuxPlayer, looper: Looper = Looper.getMainLooper()) :
        this(activity, PlayerSessionTarget(player), looper)

    public val isSupported: Boolean =
        activity.packageManager.hasSystemFeature(PackageManager.FEATURE_PICTURE_IN_PICTURE)

    private val scope = CoroutineScope(SupervisorJob() + Handler(looper).asCoroutineDispatcher().immediate)
    private val mutableActive = MutableStateFlow(false)
    private val requestedDuringAdBreak = HeldRequest(target)
    private var closed = false

    public val isActive: StateFlow<Boolean> = mutableActive.asStateFlow()

    private val layoutListener =
        View.OnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> refresh() }

    public var aspectRatio: Rational = Rational(16, 9)
        set(value) {
            field = value
            refresh()
        }

    public var sourceView: View? = null
        set(value) {
            field?.removeOnLayoutChangeListener(layoutListener)
            field = value
            value?.addOnLayoutChangeListener(layoutListener)
            refresh()
        }

    public var adBreakActive: Boolean = false
        set(value) {
            field = value
            refresh()
            if (!value && requestedDuringAdBreak.release()) {
                enter()
            }
        }

    init {
        scope.launch {
            target.playbackState.collect {
                requestedDuringAdBreak.onPlaybackState(it)
                refresh()
            }
        }
    }

    public fun enter(): Boolean {
        if (!available()) {
            return false
        }
        if (adBreakActive) {
            return requestedDuringAdBreak.hold()
        }
        return try {
            activity.enterPictureInPictureMode(parameters())
        } catch (rejected: IllegalStateException) {
            false
        }
    }

    public fun cancelPendingEntry() {
        requestedDuringAdBreak.drop()
    }

    public fun onUserLeaveHint() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S && available() && automatic()) {
            enter()
        }
    }

    public fun onPictureInPictureModeChanged(active: Boolean) {
        if (active) {
            requestedDuringAdBreak.drop()
        }
        mutableActive.value = active
    }

    public fun refresh() {
        if (closed || !isSupported || target.isClosed || activity.isDestroyed) {
            return
        }
        if (!target.setting(LuxSettings.UI_PIP_ENABLED)) {
            cancelPendingEntry()
        }
        activity.setPictureInPictureParams(parameters())
    }

    override fun close() {
        if (closed) {
            return
        }
        scope.cancel()
        sourceView = null
        requestedDuringAdBreak.drop()
        closed = true
        if (isSupported && !activity.isDestroyed && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            activity.setPictureInPictureParams(PictureInPictureParams.Builder().setAutoEnterEnabled(false).build())
        }
    }

    private fun available(): Boolean =
        !closed && isSupported && !target.isClosed && target.setting(LuxSettings.UI_PIP_ENABLED)

    private fun automatic(): Boolean =
        entersAutomatically(
            target.playbackState.value,
            target.setting(LuxSettings.UI_PIP_ENABLED),
            target.setting(LuxSettings.UI_PIP_AUTO_ENTER),
            adBreakActive,
        )

    private fun parameters(): PictureInPictureParams {
        val aspect = pictureInPictureAspect(aspectRatio.numerator, aspectRatio.denominator)
        val builder = PictureInPictureParams.Builder().setAspectRatio(Rational(aspect.width, aspect.height))
        sourceView?.let { view ->
            val bounds = Rect()
            if (view.getGlobalVisibleRect(bounds)) {
                builder.setSourceRectHint(bounds)
            }
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            builder.setAutoEnterEnabled(automatic())
        }
        return builder.build()
    }
}
