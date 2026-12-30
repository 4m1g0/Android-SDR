package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.layout.Layout
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.dp
import kotlin.math.min

/** Width of the column of controls when the window is wider than tall. */
val SIDE = 320.dp

@Composable
fun wide() = LocalWindowInfo.current.containerSize.run { width > height }

/**
 * The spectrum, map or list ([main]) with its controls. Upright: [top], [main] with [share] of the room left, [below]. Lying down: [main] takes
 * the whole height and the rest goes in a column at its right. It is one layout, so turning the phone keeps the waterfall and the place of the map.
 */
@Composable
fun ColumnScope.Panes(share: Float, top: @Composable ColumnScope.() -> Unit, below: @Composable ColumnScope.() -> Unit, main: @Composable () -> Unit) {
    val wide = wide()
    Layout({
        Column(content = top)
        Box(Modifier.testTag("main"), propagateMinConstraints = true) { main() }
        Column(content = below)
    }, Modifier.weight(1f).fillMaxWidth()) { (first, big, last), c ->
        val w = c.maxWidth
        val h = c.maxHeight
        val side = if (wide) min(SIDE.roundToPx(), w * 45 / 100) else w
        val a = first.measure(Constraints(side, side, 0, h))
        val left = h - a.height
        val room = if (wide) h else (left * share).toInt()
        val b = big.measure(Constraints.fixed(if (wide) w - side else w, room))
        val d = last.measure(Constraints.fixed(side, if (wide) left else left - room))
        layout(w, h) {
            if (wide) {
                b.place(0, 0)
                a.place(w - side, 0)
                d.place(w - side, a.height)
            } else {
                a.place(0, 0)
                b.place(0, a.height)
                d.place(0, a.height + room)
            }
        }
    }
}
