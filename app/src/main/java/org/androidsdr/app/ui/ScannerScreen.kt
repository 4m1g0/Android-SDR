package org.androidsdr.app.ui

import android.media.MediaPlayer
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.FilterChip
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.text.DateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt
import kotlin.math.roundToLong
import kotlinx.coroutines.delay
import org.androidsdr.app.Feeds
import org.androidsdr.app.Mode
import org.androidsdr.app.Phase
import org.androidsdr.app.R
import org.androidsdr.app.RadioState
import org.androidsdr.app.Recording
import org.androidsdr.app.ScanChannel
import org.androidsdr.app.ScanPreset
import org.androidsdr.app.ScanState

@Composable
fun ColumnScope.ScannerScreen(radio: RadioState) {
    val s by Feeds.scan.collectAsStateWithLifecycle()
    var adding by remember { mutableStateOf(false) }
    Panes(1f, {
        LazyRow(contentPadding = PaddingValues(horizontal = 12.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            item { OutlinedButton({ adding = true }) { Text(stringResource(R.string.add_channel), fontSize = 13.sp) } }
            items(s.own) { c -> FilterChip(true, { Feeds.removeChannel(c) }, { Text((if (c.priority) "★ " else "") + c.label.ifEmpty { mhz(c.freq.toDouble()) } + "  ×", fontSize = 13.sp) }) }
            items(ScanPreset.entries) { p -> FilterChip(p in s.presets, { Feeds.togglePreset(p) }, { Text(stringResource(p.title), fontSize = 13.sp) }) }
        }
        Now(s, radio.phase == Phase.RUNNING)
        Column(Modifier.padding(horizontal = 16.dp)) {
            Setting(stringResource(R.string.squelch), "${s.squelch} dB") {
                Slider(s.squelch.toFloat(), { v -> if (v.roundToInt() != s.squelch) Feeds.setScanSquelch(v.roundToInt()) }, valueRange = 5f..30f)
            }
            if (s.locked.isNotEmpty()) TextButton(Feeds::unlockAll) { Text(stringResource(R.string.unlock_all, s.locked.size)) }
        }
    }, {}) { Recordings(s.log, Modifier) }
    if (adding) ChannelDialog { adding = false }
}

@Composable
private fun Now(s: ScanState, running: Boolean) = Column(Modifier.fillMaxWidth().padding(12.dp, 8.dp).background(Colors.surface).padding(12.dp)) {
    val hit = s.hit
    if (hit != null) {
        Text(mhz(hit.freq.toDouble(), 5) + " MHz", fontSize = 28.sp, fontFamily = FontFamily.Monospace, color = if (hit.open) Accent else Color.Gray)
        Text(String.format(Locale.US, "%s  %s  %.0f dB  %.1f s", hit.label, hit.mode, hit.snr, hit.seconds).trim())
    } else {
        Text(stringResource(if (s.paused) R.string.paused else if (s.presets.isEmpty() && s.own.isEmpty()) R.string.no_channels else R.string.scanning), fontSize = 28.sp, color = Color.LightGray)
        Text(if (running) stringResource(R.string.scan_stats, s.channels, mhz(s.low, 3), mhz(s.high, 3)) else "")
    }
    FlowRow(Modifier.padding(top = 4.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        OutlinedButton({ Feeds.setPaused(!s.paused) }) { Text(stringResource(if (s.paused) R.string.resume else R.string.pause)) }
        OutlinedButton(Feeds::skip, enabled = hit != null) { Text(stringResource(R.string.skip)) }
        OutlinedButton({ hit?.let { Feeds.lock(it.freq) } }, enabled = hit != null) { Text(stringResource(R.string.lock)) }
    }
}

@Composable
private fun Recordings(log: List<Recording>, modifier: Modifier) = Column(modifier) {
    var playing by remember { mutableStateOf<Recording?>(null) }
    var at by remember { mutableStateOf<Long?>(null) }              // the time line is in use: one recording after another
    val player = remember { MediaPlayer() }
    val all by rememberUpdatedState(log)
    DisposableEffect(Unit) { onDispose { player.release() } }
    fun stop() { player.reset(); playing = null }
    fun play(r: Recording) {
        stop()
        runCatching {
            player.setDataSource(r.path)
            player.setOnCompletionListener {
                val next = if (at != null) all.filter { it.time > r.time }.minByOrNull { it.time } else null
                if (next != null) play(next) else { playing = null; at = null }
            }
            player.prepare()
            player.start()
            playing = r
            if (at != null) at = r.time
        }
    }
    LaunchedEffect(playing) { while (playing != null && at != null) { at = playing!!.time + player.currentPosition; delay(200) } }
    val list = rememberLazyListState()
    LaunchedEffect(playing) {                                       // the time line may play one that is out of sight
        val i = all.indexOfFirst { it.id == playing?.id }
        if (i >= 0 && at != null) list.animateScrollToItem(i)
    }
    val now = System.currentTimeMillis()
    val recent = log.filter { it.time > now - 12 * 3_600_000L }
    if (recent.isNotEmpty()) TimeBar(recent.last().time - 1000, now, at, playing != null, recent.map { it.time }, { t ->
        val r = recent.lastOrNull { it.time + (it.seconds * 1000).toLong() >= t }
        if (r != null && r != playing) { at = r.time; play(r) }
    }, {
        if (at != null) { stop(); at = null } else { at = recent.last().time; play(recent.last()) }
    }, { stop(); at = null })
    val format = remember { DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.MEDIUM) }
    LazyColumn(Modifier.weight(1f).fillMaxWidth(), list) {
        if (log.isEmpty()) item { Text(stringResource(R.string.no_recordings), Modifier.padding(16.dp), color = Color.Gray) }
        items(log, key = { it.id }) { r ->
            Row(Modifier.fillMaxWidth().clickable { at = null; if (playing == r) stop() else play(r) }.padding(start = 12.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(if (playing == r) "■" else "▶", Modifier.padding(end = 12.dp), color = Accent, fontSize = 20.sp)
                Column(Modifier.weight(1f)) {
                    Text(mhz(r.freq.toDouble(), 5) + "  " + r.label, fontFamily = FontFamily.Monospace)
                    Text(format.format(Date(r.time)) + String.format(Locale.US, "  %.1f s  %.0f dB", r.seconds, r.snr) + (r.ctcss?.let { "  CTCSS $it" } ?: ""), fontSize = 12.sp, color = Color.LightGray)
                }
                TextButton({ if (playing == r) stop(); Feeds.delete(r) }) { Text("×", fontSize = 20.sp) }
            }
        }
    }
}

@Composable
private fun ChannelDialog(close: () -> Unit) {
    var freq by remember { mutableStateOf("") }
    var label by remember { mutableStateOf("") }
    var mode by remember { mutableStateOf(Mode.NFM) }
    var priority by remember { mutableStateOf(false) }
    val hz = freq.replace(',', '.').toDoubleOrNull()?.times(1e6)?.roundToLong()?.takeIf { it in 1_000_000L..6_000_000_000L }
    AlertDialog(close, title = { Text(stringResource(R.string.add_channel)) },
        confirmButton = {
            TextButton({ if (hz != null) Feeds.addChannel(ScanChannel(hz, label.trim(), mode, mode.bandwidths[0], priority)); close() }, enabled = hz != null) { Text(stringResource(R.string.accept)) }
        },
        dismissButton = { TextButton(close) { Text(stringResource(R.string.cancel)) } },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedTextField(freq, { freq = it }, label = { Text(stringResource(R.string.frequency)) }, singleLine = true, keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal))
                OutlinedTextField(label, { label = it }, label = { Text(stringResource(R.string.name)) }, singleLine = true)
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) { for (m in listOf(Mode.NFM, Mode.AM, Mode.WFM)) FilterChip(mode == m, { mode = m }, { Text(m.name) }) }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(stringResource(R.string.priority), Modifier.weight(1f))
                    Switch(priority, { priority = it })
                }
            }
        })
}
