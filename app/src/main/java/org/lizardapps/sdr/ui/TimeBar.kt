package org.lizardapps.sdr.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Button
import androidx.compose.material3.LocalMinimumInteractiveComponentSize
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.text.DateFormat
import java.util.Date
import org.lizardapps.sdr.R

/**
 * The time line of every application: from the oldest thing kept to now. Dragging or tapping goes to that moment, reception goes on meanwhile.
 * Times are Unix milliseconds. [at]: the moment shown, null = live. [marks]: things worth going to.
 */
@Composable
fun TimeBar(from: Long, to: Long, at: Long?, playing: Boolean, marks: List<Long>, onSeek: (Long) -> Unit, onPlay: () -> Unit, onLive: () -> Unit, modifier: Modifier = Modifier) {
    val clock = remember { DateFormat.getTimeInstance(DateFormat.MEDIUM) }
    val length = (to - from).coerceAtLeast(1)
    val range by rememberUpdatedState(from to length)
    val seek by rememberUpdatedState(onSeek)
    Row(modifier.fillMaxWidth().padding(horizontal = 8.dp).testTag("time"), verticalAlignment = Alignment.CenterVertically) {
        TextButton(onPlay) { Text(if (at != null && playing) "❚❚" else "▶", fontSize = 15.sp) }
        Canvas(Modifier.weight(1f).height(40.dp).pointerInput(Unit) {
            detectTapGestures { seek(range.first + (it.x / size.width * range.second).toLong()) }
        }.pointerInput(Unit) {
            detectHorizontalDragGestures { change, _ -> seek(range.first + ((change.position.x / size.width).coerceIn(0f, 1f) * range.second).toLong()) }
        }) {
            fun x(t: Long) = ((t - from).toFloat() / length).coerceIn(0f, 1f) * size.width
            val y = size.height / 2
            val here = x(at ?: to)
            drawRect(Color(0xFF1B2740), Offset(0f, y - 3.dp.toPx()), Size(size.width, 6.dp.toPx()))
            drawRect(Accent.copy(alpha = 0.5f), Offset(0f, y - 3.dp.toPx()), Size(here, 6.dp.toPx()))
            for (m in marks) drawRect(Color(0xFFFFB74D), Offset(x(m), y - 8.dp.toPx()), Size(1.5.dp.toPx(), 16.dp.toPx()))
            drawCircle(if (at == null) Accent else Color.White, 7.dp.toPx(), Offset(here.coerceIn(7.dp.toPx(), maxOf(7.dp.toPx(), size.width - 7.dp.toPx())), y))
        }
        // Looking at the past, the way back has to be evident: a filled button, with the moment shown over it.
        if (at == null) Text("● " + stringResource(R.string.live), Modifier.padding(horizontal = 8.dp), fontSize = 12.sp, color = Accent, maxLines = 1)
        else Column(Modifier.padding(start = 6.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(clock.format(Date(at)), fontSize = 11.sp, color = Color.White, maxLines = 1)
            CompositionLocalProvider(LocalMinimumInteractiveComponentSize provides 32.dp) {
                Button(onLive, Modifier.height(32.dp), contentPadding = PaddingValues(horizontal = 10.dp)) { Text(stringResource(R.string.go_live), fontSize = 12.sp, maxLines = 1) }
            }
        }
    }
}
