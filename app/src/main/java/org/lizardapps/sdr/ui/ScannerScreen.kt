package org.lizardapps.sdr.ui

import android.media.MediaPlayer
import android.text.format.Formatter
import android.widget.Toast
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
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
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.layout
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.io.File
import java.text.DateFormat
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt
import kotlin.math.roundToLong
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import org.lizardapps.sdr.AppId
import org.lizardapps.sdr.Calls
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.Mode
import org.lizardapps.sdr.Phase
import org.lizardapps.sdr.R
import org.lizardapps.sdr.Radio
import org.lizardapps.sdr.RadioState
import org.lizardapps.sdr.Recording
import org.lizardapps.sdr.ScanChannel
import org.lizardapps.sdr.ScanState
import org.lizardapps.sdr.ScanPreset
import org.lizardapps.sdr.Share

private val Star = Color(0xFFFFB74D)
private val Danger = Color(0xFFFF6B6B)

@Composable
fun ColumnScope.ScannerScreen(radio: RadioState) {
    val s by Feeds.scan.collectAsStateWithLifecycle()
    ScannerContent(s, radio.phase == Phase.RUNNING)
}

/** The screen for a state: the tests draw it with made-up recordings. */
@Composable
fun ColumnScope.ScannerContent(s: ScanState, running: Boolean) {
    var editing by remember { mutableStateOf<ScanChannel?>(null) }
    var adding by remember { mutableStateOf(false) }
    var help by remember { mutableStateOf(false) }
    val wide = wide()
    Panes(1f, {
        // Upright the controls take half of the room at most, and the rest is for the recordings.
        Column(Modifier.layout { m, c ->
            val p = m.measure(if (wide) c else c.copy(maxHeight = c.maxHeight / 2))
            layout(p.width, p.height) { p.place(0, 0) }
        }.verticalScroll(rememberScrollState())) {
            Now(s, running)
            Row(Modifier.fillMaxWidth().padding(horizontal = 16.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(stringResource(R.string.squelch) + " ⓘ", Modifier.width(104.dp).clickable { help = true }.padding(vertical = 10.dp), fontSize = 13.sp)
                Slider(s.squelch.toFloat(), { v -> if (v.roundToInt() != s.squelch) Feeds.setScanSquelch(v.roundToInt()) }, Modifier.weight(1f), valueRange = 5f..30f)
                Text("${s.squelch} dB", Modifier.width(52.dp).padding(start = 8.dp), fontSize = 13.sp)
            }
            if (s.locked.isNotEmpty()) TextButton(Feeds::unlockAll, Modifier.padding(horizontal = 4.dp)) { Text(stringResource(R.string.unlock_all, s.locked.size)) }
            Bands(s)
            ChipRow(title = stringResource(R.string.scan_my_channels)) {
                val priority = stringResource(R.string.scan_priority_mark)
                for (c in s.own) SmallChip(c.label.ifEmpty { mhz(c.freq.toDouble()) } + (if (c.priority) " · $priority" else "") + "  ✎") { editing = c }
                OutlinedButton({ adding = true }) { Text(stringResource(R.string.add_channel), fontSize = 13.sp) }
            }
        }
    }, {}) { Recordings(s) }
    if (help) HelpDialog(stringResource(R.string.squelch), stringResource(R.string.scan_squelch_help)) { help = false }
    if (adding) ChannelDialog(null) { adding = false }
    editing?.let { c -> ChannelDialog(c) { editing = null } }
}

/** The plans of channels. Closed, it says which are chosen. */
@Composable
private fun Bands(s: ScanState) {
    val chosen = ScanPreset.entries.filter { it in s.presets }
    val names = chosen.map { stringResource(it.title) }.joinToString(", ")
    val count = remember(s.presets) { chosen.flatMap { it.channels }.distinctBy { it.freq }.size }
    val summary = if (chosen.isEmpty()) stringResource(R.string.scan_no_bands) else stringResource(R.string.scan_band_count, names, count)
    Column(Modifier.fillMaxWidth().clickable { Feeds.setBandsOpen(!s.bandsOpen) }.padding(12.dp, 8.dp)) {
        Text((if (s.bandsOpen) "▾  " else "▸  ") + stringResource(R.string.scan_bands), fontSize = 14.sp, color = Accent)
        if (!s.bandsOpen) Text(summary, fontSize = 12.sp, color = Dim, maxLines = 2, overflow = TextOverflow.Ellipsis)
    }
    if (s.bandsOpen) ChipRow { for (p in ScanPreset.entries) SmallChip(stringResource(p.title), p in s.presets) { Feeds.togglePreset(p) } }
}

@Composable
private fun Now(s: ScanState, running: Boolean) = Column(Modifier.fillMaxWidth().padding(12.dp, 4.dp).background(Colors.surface).padding(12.dp, 8.dp)) {
    val hit = s.hit
    if (hit != null) {
        Text(mhz(hit.freq.toDouble(), 5) + " MHz", fontSize = 26.sp, fontFamily = FontFamily.Monospace, color = if (hit.open) Accent else Color.Gray)
        Text(String.format(Locale.US, "%s  %s  %.0f dB  %.1f s", hit.label, hit.mode, hit.snr, hit.seconds).trim(), fontSize = 13.sp)
    } else {
        Text(stringResource(if (s.paused) R.string.paused else if (s.presets.isEmpty() && s.own.isEmpty()) R.string.no_channels else R.string.scanning), fontSize = 26.sp, color = Color.LightGray)
        Text(if (running) stringResource(R.string.scan_stats, s.channels, mhz(s.low, 3), mhz(s.high, 3)) else "", fontSize = 13.sp)
    }
    FlowRow(Modifier.padding(top = 4.dp), Arrangement.spacedBy(8.dp), Arrangement.spacedBy(8.dp), itemVerticalAlignment = Alignment.CenterVertically) {
        OutlinedButton({ Feeds.setPaused(!s.paused) }) { Text(stringResource(if (s.paused) R.string.resume else R.string.pause)) }
        @Composable fun Explained(name: Int, what: Int, click: () -> Unit) = OutlinedButton(click, enabled = hit != null, contentPadding = PaddingValues(14.dp, 4.dp)) {
            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                Text(stringResource(name), fontSize = 14.sp)
                Text(stringResource(what), fontSize = 10.sp)
            }
        }
        Explained(R.string.skip, R.string.scan_skip_sub, Feeds::skip)
        Explained(R.string.lock, R.string.scan_lock_sub) { hit?.let { Feeds.lock(it.freq) } }
    }
}

private fun length(minutes: Int) = if (minutes == 1440) R.string.scan_day else if (minutes == 0) R.string.scan_never else R.string.scan_minutes

@Composable
private fun Recordings(s: ScanState) = Column {
    var favourites by rememberSaveable { mutableStateOf(false) }
    var storage by rememberSaveable { mutableStateOf(false) }
    var playing by remember { mutableStateOf<Recording?>(null) }
    var open by remember { mutableStateOf<Long?>(null) }            // the row that shows what can be done with it
    var erasing by remember { mutableStateOf<Recording?>(null) }
    var at by remember { mutableStateOf<Long?>(null) }              // the time line is in use: one recording after another
    val player = remember { MediaPlayer() }
    val log = if (favourites) s.log.filter { it.kept } else s.log
    val all by rememberUpdatedState(log)
    DisposableEffect(Unit) { onDispose { player.release(); Feeds.scanPlaying = null } }
    fun stop() { player.reset(); playing = null; Feeds.scanPlaying = null }
    fun play(r: Recording) {
        stop()
        runCatching {
            Feeds.scanPlaying = r.path
            player.setDataSource(r.path)
            player.setOnCompletionListener {
                val next = if (at != null) all.filter { it.time > r.time }.minByOrNull { it.time } else null
                if (next != null) play(next) else { playing = null; at = null; Feeds.scanPlaying = null }
            }
            player.prepare()
            player.start()
            playing = r
            if (at != null) at = r.time
        }.onFailure { Feeds.scanPlaying = null }
    }
    fun erase(r: Recording) { if (playing?.id == r.id) { stop(); at = null }; Feeds.delete(r) }
    LaunchedEffect(playing) { while (playing != null && at != null) { at = playing!!.time + player.currentPosition; delay(200) } }
    val list = rememberLazyListState()
    LaunchedEffect(playing) {                                       // the time line may play one that is out of sight
        val i = all.indexOfFirst { it.id == playing?.id }
        if (i >= 0 && at != null) list.animateScrollToItem(i)
    }
    val context = LocalContext.current
    ChipRow {
        SmallChip(stringResource(R.string.scan_all), !favourites) { favourites = false }
        SmallChip(stringResource(R.string.scan_favourites), favourites) { favourites = true }
        val size = Formatter.formatShortFileSize(context, s.bytes + s.keptBytes)
        OutlinedButton({ storage = true }, contentPadding = PaddingValues(12.dp, 4.dp)) {
            Text(if (s.minutes == 0) stringResource(R.string.scan_never_erased, size) else stringResource(R.string.scan_kept_for, stringResource(length(s.minutes), s.minutes), size), fontSize = 12.sp)
        }
    }
    val now = System.currentTimeMillis()
    val format = remember { DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.MEDIUM) }
    val recent = log.filter { it.time > now - 12 * 3_600_000L }
    if (recent.isNotEmpty()) TimeBar(recent.last().time - 1000, now, at, playing != null, recent.map { it.time }, { t ->
        val r = recent.lastOrNull { it.time + (it.seconds * 1000).toLong() >= t }
        if (r != null && r.id != playing?.id) { at = r.time; play(r) }
    }, {
        if (at != null) { stop(); at = null } else { at = recent.last().time; play(recent.last()) }
    }, { stop(); at = null })
    LazyColumn(Modifier.weight(1f).fillMaxWidth(), list) {
        if (s.minutes > 0 && s.since == Long.MAX_VALUE && s.log.any { !it.kept }) item {
            Column(Modifier.fillMaxWidth().padding(12.dp, 4.dp).background(Colors.surface).padding(12.dp, 8.dp)) {
                Text(stringResource(R.string.scan_expire_ask, stringResource(length(s.minutes), s.minutes)), fontSize = 13.sp, color = Star)
                TextButton(Feeds::scanSeen, Modifier.align(Alignment.End)) { Text(stringResource(R.string.scan_understood)) }
            }
        }
        // Said while the recordings made before there was an expiry are still there.
        if (s.minutes > 0 && s.since != Long.MAX_VALUE && now < s.since + s.minutes * 60_000L && s.log.any { !it.kept && it.time < s.since }) item {
            Text(stringResource(R.string.scan_expire_notice, DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT).format(Date(s.since + s.minutes * 60_000L))),
                Modifier.fillMaxWidth().padding(12.dp, 4.dp).background(Colors.surface).padding(12.dp, 8.dp), fontSize = 13.sp, color = Star)
        }
        if (log.isEmpty()) item { Text(stringResource(if (favourites) R.string.scan_no_favourites else R.string.no_recordings), Modifier.padding(16.dp), color = Color.Gray) }
        items(log, key = { it.id }) { r ->
            val on = playing?.id == r.id
            Column(Modifier.fillMaxWidth().background(if (open == r.id) Accent.copy(alpha = 0.1f) else Color.Transparent)) {
                @OptIn(ExperimentalFoundationApi::class)
                Row(Modifier.fillMaxWidth().combinedClickable(onLongClick = { open = if (open == r.id) null else r.id }) { at = null; open = r.id; if (on) stop() else play(r) }.padding(start = 12.dp),
                    verticalAlignment = Alignment.CenterVertically) {
                    Text(if (on) "■" else "▶", Modifier.padding(end = 12.dp), color = Accent, fontSize = 20.sp)
                    Column(Modifier.weight(1f).padding(vertical = 4.dp)) {
                        Text(mhz(r.freq.toDouble(), 5) + "  " + r.label, fontFamily = FontFamily.Monospace, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        Text(format.format(Date(r.time)) + String.format(Locale.US, "  %.1f s  %.0f dB", r.seconds, r.snr) + (r.ctcss?.let { "  CTCSS $it" } ?: ""), fontSize = 12.sp, color = Color.LightGray)
                    }
                    val keep = stringResource(if (r.kept) R.string.scan_unkeep else R.string.scan_keep)
                    TextButton({ Feeds.keep(r, !r.kept) }, Modifier.width(48.dp).semantics { contentDescription = keep }) { Text(if (r.kept) "★" else "☆", fontSize = 18.sp, color = if (r.kept) Star else Color.Gray) }
                    val gone = stringResource(R.string.scan_erase)
                    TextButton({ if (r.kept) erasing = r else erase(r) }, Modifier.width(48.dp).semantics { contentDescription = gone }) { Text("×", fontSize = 20.sp) }
                }
                if (open == r.id) Actions(r)
            }
        }
    }
    erasing?.let { r ->
        AlertDialog({ erasing = null }, title = { Text(stringResource(R.string.scan_erase_favourite)) }, text = { Text(mhz(r.freq.toDouble(), 5) + "  " + r.label + "\n" + format.format(Date(r.time))) },
            confirmButton = { TextButton({ erase(r); erasing = null }) { Text(stringResource(R.string.scan_erase), color = Danger) } },
            dismissButton = { TextButton({ erasing = null }) { Text(stringResource(R.string.cancel)) } })
    }
    if (storage) StorageDialog(s, { storage = false }) { keptToo -> stop(); at = null; Feeds.eraseRecordings(keptToo) }
}

@Composable
private fun Actions(r: Recording) = FlowRow(Modifier.padding(start = 36.dp, end = 8.dp, bottom = 4.dp)) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val saved = stringResource(R.string.scan_saved)
    val failed = stringResource(R.string.scan_not_saved)
    fun name() = "SCAN_" + SimpleDateFormat("yyyy-MM-dd_HH-mm-ss", Locale.US).format(Date(r.time)) + "_" + mhz(r.freq.toDouble(), 5) + "MHz.wav"
    fun say(text: String) = Toast.makeText(context, text, Toast.LENGTH_SHORT).show()
    TextButton({ scope.launch { if (!Share.send(context, name(), "audio/x-wav") { File(r.path).copyTo(it, true) }) say(failed) } }) { Text(stringResource(R.string.scan_share), fontSize = 13.sp) }
    TextButton({ scope.launch { say(if (Share.download(context, name(), "audio/x-wav") { File(r.path).copyTo(it, true) }) saved else failed) } }) { Text(stringResource(R.string.scan_save), fontSize = 13.sp) }
    TextButton({ Radio.open(AppId.FM, r.freq.toDouble(), Mode.entries.find { it.name.equals(r.mode, true) }) }) { Text(stringResource(R.string.scan_listen), fontSize = 13.sp) }
}

/** How long they are kept, what they take, and erasing them. */
@Composable
private fun StorageDialog(s: ScanState, close: () -> Unit, erase: (Boolean) -> Unit) {
    val context = LocalContext.current
    var asked by rememberSaveable { mutableIntStateOf(0) }
    AlertDialog(close, title = { Text(stringResource(R.string.scan_storage)) }, confirmButton = { TextButton(close) { Text(stringResource(R.string.scan_close)) } },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                Text(stringResource(R.string.scan_storage_help), fontSize = 13.sp)
                FlowRow(Modifier.padding(vertical = 8.dp), Arrangement.spacedBy(8.dp), Arrangement.spacedBy(8.dp)) {
                    for (m in Calls.LENGTHS + 1440 + 0) SmallChip(stringResource(length(m), m), s.minutes == m) { Feeds.setScanMinutes(m) }
                }
                val kept = s.log.count { it.kept }
                Text(stringResource(R.string.scan_usage, s.log.size - kept, Formatter.formatShortFileSize(context, s.bytes), kept, Formatter.formatShortFileSize(context, s.keptBytes)), fontSize = 13.sp)
                // A second tap on the same button, now red, does it.
                fun tap(n: Int) { if (asked != n) asked = n else { erase(n == 2); close() } }
                TextButton({ tap(1) }, enabled = s.log.size > kept) { Text(stringResource(R.string.scan_erase_unkept) + if (asked == 1) "  ?" else "", color = if (asked == 1) Danger else Color.Unspecified) }
                if (kept > 0) TextButton({ tap(2) }) { Text(stringResource(R.string.scan_erase_all) + if (asked == 2) "  ?" else "", color = if (asked == 2) Danger else Color.Unspecified) }
            }
        })
}

/** A new channel, or [old] to change or remove it. */
@Composable
private fun ChannelDialog(old: ScanChannel?, close: () -> Unit) {
    var freq by remember { mutableStateOf(old?.let { String.format(Locale.US, "%.6f", it.freq / 1e6).trimEnd('0').trimEnd('.') } ?: "") }
    var label by remember { mutableStateOf(old?.label.orEmpty()) }
    var mode by remember { mutableStateOf(old?.mode ?: Mode.NFM) }
    var priority by remember { mutableStateOf(old?.priority == true) }
    val hz = freq.replace(',', '.').toDoubleOrNull()?.times(1e6)?.roundToLong()?.takeIf { it in 1_000_000L..6_000_000_000L }
    fun accept() {
        if (hz != null) {
            if (old != null && old.freq != hz) Feeds.removeChannel(old)
            Feeds.addChannel(ScanChannel(hz, label.trim(), mode, if (old?.mode == mode) old.bandwidth else mode.bandwidths[0], priority))
        }
        close()
    }
    AlertDialog(close, title = { Text(stringResource(if (old == null) R.string.add_channel else R.string.scan_edit_channel)) },
        confirmButton = { TextButton(::accept, enabled = hz != null) { Text(stringResource(R.string.accept)) } },
        dismissButton = { TextButton(close) { Text(stringResource(R.string.cancel)) } },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(8.dp)) {
                OutlinedTextField(freq, { freq = it }, label = { Text(stringResource(R.string.frequency)) }, singleLine = true, keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal))
                OutlinedTextField(label, { label = it }, label = { Text(stringResource(R.string.name)) }, singleLine = true)
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { for (m in listOf(Mode.NFM, Mode.AM, Mode.WFM)) SmallChip(m.name, mode == m) { mode = m } }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(stringResource(R.string.priority), Modifier.weight(1f))
                    Switch(priority, { priority = it })
                }
                if (old != null) TextButton({ Feeds.removeChannel(old); close() }) { Text(stringResource(R.string.scan_remove_channel), color = Danger) }
            }
        })
}
