package org.androidsdr.app.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.androidsdr.app.History
import org.androidsdr.app.R

/** The time line of the applications whose past is in [History]. [range]: what there is; without anything received there is no bar. */
@Composable
fun PastBar(range: Pair<Long, Long>?, marks: List<Long> = emptyList()) {
    val s by History.past.collectAsStateWithLifecycle()
    DisposableEffect(Unit) { onDispose(History::live) }
    if (range == null) return
    val from = maxOf(range.first, History.oldest(System.currentTimeMillis()))
    val to = maxOf(range.second, from + 1000)
    Column {
        TimeBar(from, to, s.at?.coerceIn(from, to), s.playing, marks.filter { it in from..to }, History::seek, { History.play(from) }, History::live)
        if (s.at != null) FlowRow(Modifier.padding(horizontal = 12.dp), Arrangement.spacedBy(6.dp), Arrangement.Center) {
            for (v in History.SPEEDS) FilterChip(s.speed == v, { History.setSpeed(v) }, { Text("$v×", fontSize = 12.sp) })
            Text(stringResource(R.string.keep), Modifier.align(Alignment.CenterVertically).padding(start = 8.dp), fontSize = 12.sp)
            for (m in History.LENGTHS) FilterChip(s.minutes == m, { History.setMinutes(m) }, { Text("$m min", fontSize = 12.sp) })
        } else if (to - from > 60_000) Text(stringResource(R.string.past_hint), Modifier.padding(horizontal = 16.dp), fontSize = 11.sp, color = androidx.compose.ui.graphics.Color.Gray)
    }
}
