package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.LocalMinimumInteractiveComponentSize
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.lizardapps.sdr.History
import org.lizardapps.sdr.R

/** The time line of the applications whose past is in [History]. [range]: what there is; without anything received there is no bar. [brief]: only the bar while it is live. */
@Composable
fun PastBar(range: Pair<Long, Long>?, marks: List<Long> = emptyList(), brief: Boolean = false) {
    val s by History.past.collectAsStateWithLifecycle()
    DisposableEffect(Unit) { onDispose(History::live) }
    if (range == null) return
    val from = maxOf(range.first, History.oldest(System.currentTimeMillis()))
    val to = maxOf(range.second, from + 1000)
    Column {
        TimeBar(from, to, s.at?.coerceIn(from, to), s.playing, marks.filter { it in from..to }, History::seek, { History.play(from) }, History::live)
        // How fast the past is played and how much of it is kept are different things: chips for the first, a menu for the second.
        if (s.at != null) ChipRow {
            Text(stringResource(R.string.speed), fontSize = 12.sp, color = Dim)
            for (v in History.SPEEDS) SmallChip("$v×", s.speed == v) { History.setSpeed(v) }
            Keep(s.minutes)
        } else if (!brief) Row(Modifier.fillMaxWidth().padding(start = 12.dp, end = 4.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.past_hint), Modifier.weight(1f), fontSize = 11.sp, color = Dim)
            Keep(s.minutes)
        }
    }
}

@Composable
private fun Keep(minutes: Int) = Box {
    var open by remember { mutableStateOf(false) }
    CompositionLocalProvider(LocalMinimumInteractiveComponentSize provides 32.dp) {
        TextButton({ open = true }, Modifier.height(32.dp), contentPadding = PaddingValues(horizontal = 8.dp)) { Text(stringResource(R.string.keep_menu, minutes) + " ▾", fontSize = 12.sp, maxLines = 1) }
    }
    DropdownMenu(open, { open = false }) {
        for (m in History.LENGTHS) DropdownMenuItem({ Text(stringResource(R.string.keep_menu, m)) }, { History.setMinutes(m); open = false })
    }
}
