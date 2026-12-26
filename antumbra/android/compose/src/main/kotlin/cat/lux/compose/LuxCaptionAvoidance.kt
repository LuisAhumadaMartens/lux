package cat.lux.compose

import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.Easing
import androidx.compose.animation.core.VectorConverter
import androidx.compose.animation.core.tween
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.runtime.withFrameMillis
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.layout.LayoutCoordinates
import androidx.compose.ui.layout.findRootCoordinates
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.platform.LocalDensity
import kotlinx.coroutines.delay

private const val MOVE_MILLIS = 135
private const val RELAX_MILLIS = 100L
private val easeOut = Easing { fraction ->
    val remaining = 1f - fraction
    1f - remaining * remaining * remaining
}

internal val LocalCaptionBounds = staticCompositionLocalOf<LuxCaptionLayoutState?> { null }

public class LuxCaptionLayoutState {
    private var viewport: LayoutCoordinates? = null
    private val parts = mutableMapOf<Any, LayoutCoordinates>()
    internal var occupied by mutableStateOf(emptyList<Rect>())
        private set

    internal fun viewport(coordinates: LayoutCoordinates?) {
        viewport = coordinates
        publish()
    }

    internal fun part(key: Any, coordinates: LayoutCoordinates?) {
        if (coordinates == null) parts.remove(key) else parts[key] = coordinates
        publish()
    }

    private fun publish() {
        val root = viewport
        occupied =
            if (root == null || !root.isAttached) {
                emptyList()
            } else {
                val tree = root.findRootCoordinates()
                val frame = Rect(0f, 0f, root.size.width.toFloat(), root.size.height.toFloat())
                parts.values.mapNotNull { part ->
                    if (part.isAttached && part.findRootCoordinates() === tree) {
                        root.localBoundingBoxOf(part).intersect(frame).takeUnless { it.isEmpty }
                    } else {
                        null
                    }
                }
            }
    }
}

@Composable
internal fun Modifier.captionObstacle(): Modifier {
    val bounds = LocalCaptionBounds.current ?: return this
    return luxCaptionObstacle(bounds)
}

@Composable
public fun Modifier.luxCaptionObstacle(layout: LuxCaptionLayoutState): Modifier {
    val key = remember(layout) { Any() }
    DisposableEffect(layout) { onDispose { layout.part(key, null) } }
    return onGloballyPositioned { layout.part(key, it) }
}

internal fun captionTarget(home: Rect, safe: Rect, occupied: List<Rect>): Offset {
    if (home.isEmpty || safe.isEmpty) return Offset.Zero
    val left = home.left.coerceIn(safe.left, maxOf(safe.left, safe.right - home.width))
    val top = home.top.coerceIn(safe.top, maxOf(safe.top, safe.bottom - home.height))
    val base = Offset(left - home.left, top - home.top)
    if (home.width > safe.width || home.height > safe.height) return base
    if (occupied.none { !it.isEmpty && it.overlaps(home.translate(base)) }) return base
    val right = safe.right - home.width
    val bottom = safe.bottom - home.height
    val xs = mutableSetOf(left, safe.left, right)
    val obstacles = occupied.filterNot { it.isEmpty }.sortedBy { it.top }
    for (rect in obstacles) {
        xs.add((rect.left - home.width).coerceIn(safe.left, right))
        xs.add(rect.right.coerceIn(safe.left, right))
    }

    var best = base
    var distance = Float.POSITIVE_INFINITY
    fun consider(x: Float, y: Float) {
        val offset = Offset(x - home.left, y - home.top)
        val score = (offset - base).getDistanceSquared()
        val preferred = offset.y < best.y || (offset.y == best.y && offset.x < best.x)
        if (score < distance || (score == distance && preferred)) {
            best = offset
            distance = score
        }
    }

    for (x in xs) {
        var low = safe.top
        for (rect in obstacles) {
            if (x <= rect.left - home.width || x >= rect.right) continue
            val high = minOf(bottom, rect.top - home.height)
            if (low <= high) consider(x, top.coerceIn(low, high))
            low = maxOf(low, rect.bottom)
            if (low > bottom) break
        }
        if (low <= bottom) consider(x, top.coerceIn(low, bottom))
    }
    return best
}

@Composable
public fun <K : Any> rememberLuxCaptionOffsets(
    layout: LuxCaptionLayoutState,
    homes: Map<K, Rect>,
    safe: Rect,
    avoidControls: Boolean = true,
    reducedMotion: Boolean = false,
): Map<K, Offset> {
    if (!avoidControls || homes.isEmpty()) return homes.mapValues { Offset.Zero }
    val occupied = layout.occupied
    val groups = homes.entries.sortedBy { entry -> occupied.any { it.overlaps(entry.value) } }
    val settled = mutableListOf<Pair<Rect, Rect>>()
    val offsets = mutableMapOf<K, Offset>()
    for ((id, home) in groups) {
        val blockers = occupied + settled.filterNot { (original, _) -> original.overlaps(home) }.map { it.second }
        val area =
            if (blockers.any { it.overlaps(home) }) {
                safe
            } else {
                Rect(
                    minOf(safe.left, home.left),
                    minOf(safe.top, home.top),
                    maxOf(safe.right, home.right),
                    maxOf(safe.bottom, home.bottom),
                )
            }
        val (displayed, target) = key(layout, id) {
            captionMotion(home, area, blockers, reducedMotion)
        }
        settled.add(home to home.translate(target))
        offsets[id] = displayed
    }
    return offsets
}

@Composable
internal fun captionMotion(
    home: Rect,
    safe: Rect,
    occupied: List<Rect>,
    reducedMotion: Boolean,
): Pair<Offset, Offset> {
    val desired = remember(home, safe, occupied) { captionTarget(home, safe, occupied) }
    val motion = remember { Animatable(desired, Offset.VectorConverter) }
    val target = remember(motion) { mutableStateOf(desired) }
    val previous = home.translate(target.value)
    val clear = previous.intersect(safe) == previous && occupied.none { it.overlaps(previous) }
    val deadZone = LocalDensity.current.density
    val next =
        if (desired != Offset.Zero && clear && (desired - target.value).getDistance() <= deadZone) {
            target.value
        } else {
            desired
        }
    val relaxingSince = remember(motion) { mutableStateOf<Long?>(null) }
    LaunchedEffect(motion, next, clear, reducedMotion) {
        if (next != target.value && clear) {
            val now = withFrameMillis { it }
            val since = relaxingSince.value ?: now
            relaxingSince.value = since
            delay((since + RELAX_MILLIS - now).coerceAtLeast(0L))
        } else {
            relaxingSince.value = null
        }
        target.value = next
        if (reducedMotion) motion.snapTo(next) else motion.animateTo(next, tween(MOVE_MILLIS, easing = easeOut))
        relaxingSince.value = null
    }
    fun bounded(offset: Offset): Offset = Offset(
        (home.left + offset.x).coerceIn(safe.left, maxOf(safe.left, safe.right - home.width)) - home.left,
        (home.top + offset.y).coerceIn(safe.top, maxOf(safe.top, safe.bottom - home.height)) - home.top,
    )
    return bounded(motion.value) to bounded(target.value)
}
