package cat.lux.compose

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.relocation.BringIntoViewRequester
import androidx.compose.foundation.relocation.bringIntoViewRequester
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicText
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import cat.lux.LuxUiIntent
import cat.lux.core.LuxUiMenu
import cat.lux.core.LuxUiMenuNode
import cat.lux.core.LuxUiMenuNodeKind

@Composable
internal fun LuxMenuPanel(
    state: LuxChromeState,
    style: LuxStyle,
    strings: LuxStrings,
    menu: LuxUiMenu,
    modifier: Modifier = Modifier,
) {
    var node = menu.root ?: return
    for (index in menu.path) {
        node = node.children.getOrNull(index) ?: return
    }
    Column(
        modifier =
            modifier
                .testTag("menu")
                .captionObstacle()
                .widthIn(min = style.target * MENU_MINIMUM_TARGETS, max = style.target * MENU_MAXIMUM_TARGETS)
                .clip(RoundedCornerShape(style.panelRadius))
                .background(style.panel)
                .verticalScroll(rememberScrollState())
                .padding(style.small),
    ) {
        if (menu.path.isNotEmpty()) {
            MenuRow(
                style = style,
                label = strings.text(node.labelKey, node.labelArgs),
                mark = strings.icon("icon.seek_back"),
                highlighted = false,
                action = Modifier.clickable(role = Role.Button) { state.send(LuxUiIntent.MenuBack, 0, 0.0) },
            )
        }
        node.children.forEachIndexed { index, item ->
            MenuRow(
                style = style,
                label = strings.text(item.labelKey, item.labelArgs),
                mark = if (item.selected) strings.icon("icon.dot") else null,
                highlighted = index == menu.highlighted,
                action = item.action { state.send(LuxUiIntent.MenuPick, index, 0.0) },
            )
        }
    }
}

private fun LuxUiMenuNode.action(pick: () -> Unit): Modifier =
    when (kind) {
        LuxUiMenuNodeKind.Choice -> Modifier.selectable(selected = selected, role = Role.RadioButton, onClick = pick)
        LuxUiMenuNodeKind.Toggle ->
            Modifier.toggleable(value = selected, role = Role.Switch, onValueChange = { pick() })
        LuxUiMenuNodeKind.Submenu -> Modifier.clickable(role = Role.Button, onClick = pick)
    }

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun MenuRow(
    style: LuxStyle,
    label: String,
    mark: Int?,
    highlighted: Boolean,
    action: Modifier,
) {
    val requester = remember { BringIntoViewRequester() }
    LaunchedEffect(highlighted) {
        if (highlighted) {
            requester.bringIntoView()
        }
    }
    Row(
        modifier =
            Modifier
                .bringIntoViewRequester(requester)
                .heightIn(min = style.target)
                .widthIn(min = style.target * MENU_MINIMUM_TARGETS)
                .luxFocusRing(highlighted, style)
                .focusProperties { canFocus = false }
                .then(action)
                .padding(horizontal = style.small),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(style.small),
    ) {
        if (mark != null) {
            Image(
                painter = painterResource(mark),
                contentDescription = null,
                modifier = Modifier.size(style.medium),
                colorFilter = ColorFilter.tint(style.body.color),
            )
        } else {
            Spacer(modifier = Modifier.size(style.medium))
        }
        BasicText(text = label, style = style.body)
    }
}

private const val MENU_MINIMUM_TARGETS = 4
private const val MENU_MAXIMUM_TARGETS = 7
