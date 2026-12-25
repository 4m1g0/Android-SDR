package org.androidsdr.app.ui

import android.widget.Toast
import androidx.annotation.StringRes
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.FilterChip
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.text.DateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt
import kotlinx.coroutines.delay
import org.androidsdr.app.AppId
import org.androidsdr.app.Call
import org.androidsdr.app.CallBook
import org.androidsdr.app.CallFilter
import org.androidsdr.app.Calls
import org.androidsdr.app.Feeds
import org.androidsdr.app.Playback
import org.androidsdr.app.R
import org.androidsdr.app.Radio
import org.androidsdr.app.RadioState
import org.androidsdr.app.TetraCodec
import org.androidsdr.app.VoiceEvent
import org.androidsdr.app.VoiceState
import org.androidsdr.app.VoiceText
import org.androidsdr.app.double
import org.androidsdr.app.objects
import org.androidsdr.app.text
import org.json.JSONObject

private val Amber = Color(0xFFFFB74D)
private val Red = Color(0xFFFF6B6B)
private val Green = Color(0xFF3DDC97)
private const val ACTIVITY_MS = 300_000L
private enum class Tab { CALLS, TEXTS, PEOPLE, SIGNALLING, NETWORK }

@Composable
fun ColumnScope.VoiceScreen(radio: RadioState) {
    val app = radio.app
    val s by Feeds.voice(app).collectAsStateWithLifecycle()
    val all by Calls.list(app).collectAsStateWithLifecycle()
    val filter by Calls.filter(app).collectAsStateWithLifecycle()
    val book by Calls.book.collectAsStateWithLifecycle()
    val replay by Calls.playback.collectAsStateWithLifecycle()
    val playing = replay?.call?.key
    val shown = remember(all, filter, book, playing) { all.filter { it.key == playing || Calls.matches(it, filter, book) } }
    var tab by rememberSaveable { mutableStateOf(Tab.CALLS) }
    var open by rememberSaveable { mutableStateOf<String?>(null) }
    var naming by rememberSaveable { mutableStateOf<String?>(null) }
    var storage by rememberSaveable { mutableStateOf(false) }
    val list = rememberLazyListState()
    DisposableEffect(app) { onDispose { Calls.live() } }
    LaunchedEffect(playing) {                           // the list follows what is heard
        val at = shown.indexOfFirst { it.key == playing }
        if (tab == Tab.CALLS && at >= 0 && list.layoutInfo.visibleItemsInfo.none { it.key == playing }) list.animateScrollToItem(at + HEADER)
    }
    Panes(0.28f, { Dial(radio) }, {
        Timeline(app, shown, replay, book.minutes)
        LazyColumn(Modifier.weight(1f).fillMaxWidth().testTag("calls"), list) {
            item("status") { Status(app, s) }
            item("slots") { Slots(app, s, all, book) }
            item("tabs") { Tabs(tab, all.size, s.messages.size) { tab = it } }       // HEADER: these three and the filters
            when (tab) {
                Tab.CALLS -> {
                    item("filters") { Filters(app, filter, book) { storage = true } }
                    if (shown.isEmpty()) item("none") { Nothing(if (all.isEmpty()) R.string.call_no_calls else R.string.call_no_match) }
                    items(shown, key = { it.key }) { c ->
                        CallRow(c, book, replay?.takeIf { it.call.key == c.key }, open == c.key, { open = if (open == c.key) null else c.key }) { naming = it }
                    }
                }
                Tab.TEXTS -> events(s.messages, R.string.call_no_texts, true)
                Tab.SIGNALLING -> events(s.events, R.string.call_no_signalling, false)
                Tab.PEOPLE -> people(app, all, book, { naming = it }) { change -> Calls.setFilter(app) { change }; tab = Tab.CALLS }
                Tab.NETWORK -> item("network") { Network(app, s) }
            }
        }
    }) { Spectrum(radio) }
    naming?.let { key -> NameDialog(key, book) { naming = null } }
    if (storage) StorageDialog(app, book, all.any { it.kept }) { storage = false }
}

private const val HEADER = 4

/** The past of all the applications has the same bar; here its marks are the calls that can be heard, and it plays the ones in the list. */
@Composable
private fun Timeline(app: AppId, shown: List<Call>, replay: Playback?, minutes: Int) {
    val now by produceState(System.currentTimeMillis()) { while (true) { delay(500); value = System.currentTimeMillis() } }
    val marks = remember(shown) { shown.filter { it.path != null }.map { it.time } }
    val limit = now - minutes * 60_000L
    val from = minOf(marks.lastOrNull { it >= limit } ?: now, now - 60_000)
    TimeBar(from, now, replay?.at?.coerceIn(from, now), replay?.playing == true, marks.filter { it >= from }, { Calls.seek(app, it) }, { Calls.toggle(app) }, Calls::live)
}

@Composable
private fun Status(app: AppId, s: VoiceState) = Column(Modifier.fillMaxWidth().background(Colors.surface).padding(12.dp, 4.dp)) {
    val dmr = app == AppId.DMR
    val m = s.status
    val signal = if (dmr) m?.optJSONObject("signal") else m
    val locked = signal?.optBoolean(if (dmr) "locked" else "lock") == true
    Text(if (locked) (if (dmr) dmrNetwork(m, signal!!) else tetraNetwork(m!!)) else stringResource(R.string.no_signal), color = if (locked) Accent else Color.Gray, fontSize = 13.sp)
    if (locked && !dmr && m!!.optBoolean("encryption")) Text(stringResource(R.string.network_encrypted), fontSize = 12.sp, color = Amber)
    if (dmr) return@Column
    val codec by TetraCodec.state.collectAsStateWithLifecycle()
    when (codec) {
        TetraCodec.State.NONE, TetraCodec.State.READY -> {}
        TetraCodec.State.PREPARING -> Text(stringResource(R.string.codec_preparing), fontSize = 12.sp, color = Color.Gray)
        TetraCodec.State.OFFLINE, TetraCodec.State.FAILED -> Text(stringResource(if (codec == TetraCodec.State.OFFLINE) R.string.codec_offline else R.string.codec_failed),
            Modifier.clickable { TetraCodec.prepare() }, fontSize = 12.sp, color = Amber)
    }
}

@Composable
private fun dmrNetwork(m: JSONObject?, signal: JSONObject) = listOfNotNull(
    dmrMode(signal.text("mode")), signal.text("cc")?.let { "CC $it" }, signal.double("mer_db")?.let { String.format(Locale.US, "MER %.0f dB", it) },
    signal.double("ber")?.let { String.format(Locale.US, "BER %.1f %%", it * 100) }, m?.optJSONObject("site")?.text("text"),
).joinToString("  ")

private fun tetraNetwork(m: JSONObject) = listOfNotNull(
    m.text("mode"), m.text("mcc")?.let { "MCC $it" }, m.text("mnc")?.let { "MNC $it" }, m.text("la")?.let { "LA $it" }, m.text("cc")?.let { "CC $it" },
    String.format(Locale.US, "%.0f %%", m.optDouble("quality", 0.0) * 100),
).joinToString("  ")

@Composable
private fun dmrMode(mode: String?) = when (mode) {
    "repeater" -> stringResource(R.string.call_mode_repeater)
    "simplex" -> stringResource(R.string.call_mode_simplex)
    "direct" -> stringResource(R.string.call_mode_direct)
    else -> mode
}

/** A line for each slot: a tap listens to it. Under it, its calls in the last minutes. */
@Composable
private fun Slots(app: AppId, s: VoiceState, all: List<Call>, book: CallBook) = Column(Modifier.fillMaxWidth().background(Colors.surface).padding(8.dp, 0.dp, 8.dp, 4.dp)) {
    val now by produceState(System.currentTimeMillis()) { while (true) { delay(1000); value = System.currentTimeMillis() } }
    val r = LocalResources.current
    val hearing = VoiceText.hearing(s.status)
    val rows = s.status?.optJSONArray("slots")?.objects()
    FilterChip(s.slot == "auto", { Feeds.setSlot(app, "auto") }, { Text(stringResource(R.string.auto), fontSize = 12.sp) }, Modifier.height(32.dp))
    for (n in 1..if (app == AppId.DMR) 2 else 4) {
        val call = all.firstOrNull { it.live && it.slot == n }
        val row = rows?.getOrNull(n - 1)
        val doing = when {
            call != null -> VoiceText.from(r, call, book) + " → " + VoiceText.to(r, call, book) + "  " + VoiceText.duration(call.seconds)
            row?.optBoolean("active") == true -> stringResource(R.string.call_now_talking)
            else -> when (row?.text("doing")) {
                "idle" -> stringResource(R.string.call_doing_idle)
                "data" -> stringResource(R.string.call_doing_data)
                "control" -> stringResource(R.string.call_doing_control)
                "voice" -> stringResource(R.string.voice)
                else -> "–"
            }
        }
        Column(Modifier.fillMaxWidth().clickable { Feeds.setSlot(app, "$n") }.background(if (s.slot == "$n") Accent.copy(alpha = 0.15f) else Color.Transparent).padding(4.dp, 5.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(if (hearing == n) "🔊" else "", Modifier.width(22.dp), fontSize = 12.sp)
                Text(stringResource(R.string.slot, n), Modifier.padding(end = 8.dp), fontSize = 13.sp, color = if (call != null) Accent else Color.LightGray)
                Text(doing, Modifier.weight(1f), fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis, color = if (call != null) Color.White else Color.Gray)
                if (call?.json?.optBoolean("emergency") == true) Text("🆘")
                if (call?.encrypted == true || row?.optBoolean("encrypted") == true) Text("🔒", fontSize = 12.sp)
            }
            val turns = remember(all, n) { all.filter { it.slot == n } }
            Canvas(Modifier.fillMaxWidth().padding(top = 3.dp).height(6.dp)) {
                fun x(t: Long) = (1 - (now - t).toFloat() / ACTIVITY_MS).coerceIn(0f, 1f) * size.width
                drawRect(Color(0xFF1B2740))
                for (c in turns) {
                    val end = if (c.live) now else c.end
                    if (now - end > ACTIVITY_MS) break
                    drawRect(color(c), Offset(x(c.time), 0f), Size((x(end) - x(c.time)).coerceAtLeast(2f), size.height))
                }
            }
        }
    }
}

private fun color(c: Call) = if (c.encrypted) Red else if (c.path != null || c.live && c.json.optDouble("audio_s", 0.0) > 0) Green else Amber

@Composable
private fun Tabs(tab: Tab, calls: Int, texts: Int, choose: (Tab) -> Unit) = FlowRow(Modifier.padding(12.dp, 2.dp), Arrangement.spacedBy(6.dp)) {
    for (t in Tab.entries) FilterChip(tab == t, { choose(t) }, {
        Text(when (t) {
            Tab.CALLS -> stringResource(R.string.call_calls, calls)
            Tab.TEXTS -> stringResource(R.string.call_texts, texts)
            Tab.PEOPLE -> stringResource(R.string.call_people)
            Tab.SIGNALLING -> stringResource(R.string.call_signalling)
            Tab.NETWORK -> stringResource(R.string.call_network)
        }, fontSize = 12.sp)
    }, Modifier.height(32.dp))
}

@Composable
private fun Filters(app: AppId, f: CallFilter, book: CallBook, storage: () -> Unit) = Column(Modifier.padding(horizontal = 12.dp)) {
    var searching by rememberSaveable { mutableStateOf(f.text.isNotEmpty()) }
    fun set(change: (CallFilter) -> CallFilter) = Calls.setFilter(app, change)
    FlowRow(Modifier.padding(vertical = 2.dp), Arrangement.spacedBy(6.dp)) {
        val chip = Modifier.height(30.dp)
        val slots = if (app == AppId.DMR) 2 else 4
        FilterChip(f.slot != 0, { set { it.copy(slot = (it.slot + 1) % (slots + 1)) } }, { Text(if (f.slot == 0) stringResource(R.string.call_all_slots) else "S${f.slot}", fontSize = 11.sp) }, chip)
        f.group?.let { g -> FilterChip(true, { set { it.copy(group = null) } }, { Text(stringResource(R.string.call_only_group, book.group(app, g) ?: g), fontSize = 11.sp) }, chip) }
        FilterChip(f.unheard, { set { it.copy(unheard = !it.unheard) } }, { Text(stringResource(R.string.call_unheard), fontSize = 11.sp) }, chip)
        FilterChip(f.kept, { set { it.copy(kept = !it.kept) } }, { Text(stringResource(R.string.call_kept_calls), fontSize = 11.sp) }, chip)
        FilterChip(searching, { searching = !searching; if (!searching) set { it.copy(text = "") } }, { Text(stringResource(R.string.call_search), fontSize = 11.sp) }, chip)
        FilterChip(false, storage, { Text(stringResource(R.string.call_storage, book.minutes, (book.bytes / 1e6).roundToInt()), fontSize = 11.sp) }, chip)
    }
    if (searching) OutlinedTextField(f.text, { t -> set { it.copy(text = t) } }, Modifier.fillMaxWidth(), singleLine = true, placeholder = { Text(stringResource(R.string.call_search_hint)) })
}

@Composable
private fun Nothing(@StringRes text: Int) = Text(stringResource(text), Modifier.padding(16.dp), color = Color.Gray, fontSize = 13.sp)

@Composable
private fun CallRow(c: Call, book: CallBook, replay: Playback?, open: Boolean, toggle: () -> Unit, name: (String) -> Unit) {
    val r = LocalResources.current
    val time = remember { DateFormat.getTimeInstance(DateFormat.MEDIUM) }
    Column(Modifier.fillMaxWidth().background(if (replay != null) Accent.copy(alpha = 0.12f) else Color.Transparent)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            val on = replay?.playing == true
            val says = stringResource(if (on) R.string.call_pause_replay else R.string.call_replay)
            TextButton({ if (replay != null) Calls.toggle(c.app) else Calls.play(c) }, Modifier.width(48.dp).semantics { contentDescription = says }, enabled = c.path != null) {
                Text(if (on) "❚❚" else if (c.path != null) "▶" else if (c.encrypted) "🔒" else if (c.live) "●" else "–", fontSize = 16.sp, color = if (c.path != null) Accent else Color.Gray)
            }
            Column(Modifier.weight(1f).clickable(onClick = toggle).padding(vertical = 5.dp)) {
                Text(VoiceText.from(r, c, book) + " → " + VoiceText.to(r, c, book), fontSize = 14.sp, maxLines = if (open) 4 else 1, overflow = TextOverflow.Ellipsis,
                    color = if (c.path != null && !c.heard) Color.White else Color.LightGray)
                Text(listOfNotNull(time.format(Date(c.time)), "S${c.slot}", VoiceText.duration(c.seconds), stringResource(R.string.call_now_talking).takeIf { c.live },
                    stringResource(R.string.encrypted).takeIf { c.encrypted }, stringResource(R.string.emergency).takeIf { c.json.optBoolean("emergency") },
                    c.json.double("level_db")?.let { String.format(Locale.US, "%.0f dB", it) }).joinToString("  "), fontSize = 12.sp, color = if (c.encrypted) Red else Color.Gray)
            }
            val keep = stringResource(if (c.kept) R.string.call_unkeep_call else R.string.call_keep_call)
            if (c.path != null) TextButton({ Calls.keep(c, !c.kept) }, Modifier.width(48.dp).semantics { contentDescription = keep }) { Text(if (c.kept) "★" else "☆", fontSize = 18.sp, color = if (c.kept) Amber else Color.Gray) }
        }
        if (replay != null) Row(Modifier.padding(start = 48.dp, end = 12.dp, bottom = 4.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
            LinearProgressIndicator({ (replay.position / 1000f / c.audio.toFloat().coerceAtLeast(0.1f)).coerceIn(0f, 1f) }, Modifier.weight(1f))
            Text(VoiceText.duration(replay.position / 1000.0) + " / " + VoiceText.duration(c.audio), fontSize = 11.sp)
        }
        if (open) Details(c, name)
    }
}

@Composable
private fun Details(c: Call, name: (String) -> Unit) = Column(Modifier.padding(start = 48.dp, end = 8.dp, bottom = 6.dp)) {
    val j = c.json
    val yes = stringResource(R.string.call_yes)
    val no = stringResource(R.string.call_no)
    val kind = if (c.dst == null) null else listOfNotNull(stringResource(if (c.group) R.string.call_group_call else R.string.call_private_call), stringResource(R.string.call_broadcast).takeIf { j.optBoolean("broadcast") })
        .joinToString(", ")
    val secret = when {
        c.encrypted -> listOfNotNull(yes, j.text("alg"), j.text("key_id")?.let { stringResource(R.string.call_f_key, it) }).joinToString(", ")
        j.isNull("encrypted") -> stringResource(R.string.call_not_speech)
        else -> no
    }
    Facts(listOf(
        R.string.call_f_channel to j.double("freq_hz")?.let { mhz(it, 5) + " MHz" }, R.string.call_f_mode to dmrMode(j.text("mode")), R.string.call_f_colour to j.text("cc"),
        R.string.call_f_type to kind, R.string.call_f_call_id to j.text("call_id"), R.string.call_f_from to c.src, R.string.call_f_to to c.dst, R.string.call_f_alias to c.alias,
        R.string.call_f_encryption to secret, R.string.call_f_late to yes.takeIf { j.optBoolean("late_entry") }, R.string.call_f_offset to j.text("offset_hz")?.let { "$it Hz" },
        R.string.call_f_errors to j.double("ber")?.let { String.format(Locale.US, "%.1f %%", it * 100) }, R.string.call_f_audio to c.audio.takeIf { c.path != null }?.let(VoiceText::duration),
        R.string.call_f_position to j.optJSONObject("gps")?.let { g -> String.format(Locale.US, "%.5f, %.5f", g.optDouble("lat"), g.optDouble("lon")) + (g.text("error_m")?.let { " ±$it m" } ?: "") },
    ))
    val context = LocalContext.current
    val saved = stringResource(R.string.call_call_saved)
    val failed = stringResource(R.string.call_call_not_saved)
    FlowRow {
        @Composable fun Do(@StringRes text: Int, what: () -> Unit) = TextButton(what) { Text(stringResource(text), fontSize = 13.sp) }
        if (c.path != null) {
            Do(R.string.call_save_call) { Calls.save(c) { ok -> Toast.makeText(context, if (ok) saved else failed, Toast.LENGTH_SHORT).show() } }
            Do(R.string.call_share_call) { Calls.share(c, context) }
        }
        if (c.group && c.dst != null) {
            Do(R.string.call_filter_group) { Calls.setFilter(c.app) { it.copy(group = c.dst) } }
            Do(R.string.call_name_group) { name("${c.app} g ${c.dst}") }
        }
        if (c.src != null) Do(R.string.call_name_radio) { name("${c.app} r ${c.src}") }
        if (!c.live) Do(R.string.call_erase_call) { Calls.erase(c) }
    }
}

/** Those without a value are left out. */
@Composable
private fun Facts(rows: List<Pair<Int, String?>>) = SelectionContainer {
    Column {
        for ((k, v) in rows) if (v != null) Row {
            Text(stringResource(k), Modifier.weight(0.45f), fontSize = 12.sp, color = Accent)
            Text(v, Modifier.weight(0.55f), fontSize = 12.sp)
        }
    }
}

private fun LazyListScope.events(list: List<VoiceEvent>, @StringRes none: Int, important: Boolean) {
    if (list.isEmpty()) item("none") { Nothing(none) }
    items(list, key = { it.id }) { e ->
        val time = remember { DateFormat.getTimeInstance(DateFormat.MEDIUM) }
        Row(Modifier.padding(12.dp, 3.dp), Arrangement.spacedBy(8.dp)) {
            Text(time.format(Date(e.time)), fontSize = 12.sp, color = Color.Gray)
            SelectionContainer { Text(e.text, fontSize = 13.sp, color = if (important) Color.White else Color.LightGray) }
        }
    }
}

private class Seen(val id: String, val times: Int, val seconds: Double, val last: Long)

/** Who has been heard in the calls that are kept: a tap shows only their calls. */
private fun LazyListScope.people(app: AppId, all: List<Call>, book: CallBook, name: (String) -> Unit, only: (CallFilter) -> Unit) {
    fun seen(id: (Call) -> String?) = all.groupBy(id).mapNotNull { (k, l) -> k?.let { Seen(it, l.size, l.sumOf { c -> c.seconds }, l.maxOf { c -> c.time }) } }.sortedByDescending { it.last }
    val groups = seen { c -> c.dst.takeIf { c.group } }
    val radios = seen { it.src }
    if (groups.isEmpty() && radios.isEmpty()) item("none") { Nothing(R.string.call_no_people) }
    for ((title, list) in listOf(R.string.call_groups to groups, R.string.call_radios to radios)) {
        if (list.isEmpty()) continue
        val g = title == R.string.call_groups
        item("title $g") { Text(stringResource(title), Modifier.padding(12.dp, 6.dp, 12.dp, 0.dp), color = Accent, fontSize = 13.sp) }
        items(list, key = { "$g ${it.id}" }) { p ->
            val time = remember { DateFormat.getTimeInstance(DateFormat.MEDIUM) }
            Row(Modifier.fillMaxWidth().clickable { only(if (g) CallFilter(group = p.id) else CallFilter(text = p.id)) }.padding(start = 12.dp), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f).padding(vertical = 4.dp)) {
                    Text(listOfNotNull(p.id, if (g) book.group(app, p.id) else book.radio(app, p.id)).joinToString("  "), fontSize = 14.sp)
                    Text(stringResource(R.string.call_heard_times, p.times, VoiceText.duration(p.seconds), time.format(Date(p.last))), fontSize = 12.sp, color = Color.Gray)
                }
                val says = stringResource(if (g) R.string.call_name_group else R.string.call_name_radio)
                TextButton({ name("$app ${if (g) "g" else "r"} ${p.id}") }, Modifier.semantics { contentDescription = says }) { Text("✎", fontSize = 16.sp) }
            }
        }
    }
}

@Composable
private fun Network(app: AppId, s: VoiceState) = Column(Modifier.padding(12.dp, 6.dp)) {
    val m = s.status
    if (m == null) Nothing(R.string.no_signal) else {
        val yes = stringResource(R.string.call_yes)
        val no = stringResource(R.string.call_no)
        fun flag(j: JSONObject, k: String) = if (j.isNull(k)) null else if (j.optBoolean(k)) yes else no
        fun hz(j: JSONObject, k: String) = j.double(k)?.let { String.format(Locale.US, "%+.0f Hz", it) }
        fun db(j: JSONObject, k: String) = j.double(k)?.let { String.format(Locale.US, "%.0f dB", it) }
        if (app == AppId.DMR) {
            val g = m.optJSONObject("signal") ?: JSONObject()
            val n = m.optJSONObject("stats") ?: JSONObject()
            val site = m.optJSONObject("site")
            Facts(listOf(
                R.string.call_f_mode to dmrMode(g.text("mode")), R.string.call_f_colour to g.text("cc"), R.string.call_f_level to db(g, "level_db"), R.string.call_f_quality to db(g, "mer_db")?.let { "MER $it" },
                R.string.call_f_errors to g.double("ber")?.let { String.format(Locale.US, "%.2f %%", it * 100) }, R.string.call_f_offset to hz(g, "offset_hz"),
                R.string.call_f_deviation to g.text("deviation_hz")?.let { "$it Hz" }, R.string.call_f_inverted to yes.takeIf { g.optBoolean("inverted") },
                R.string.call_f_site to site?.let { "${it.optString("site")} · ${it.optString("net")} · ${it.optString("model")} · ${it.optString("syscode")}" },
                R.string.call_f_activity to m.optJSONObject("activity")?.optJSONArray("slots")?.let { a -> "S1 ${a.optString(0)}, S2 ${a.optString(1)}" },
                R.string.call_f_all_bursts to n.text("bursts"), R.string.call_f_checks to "${n.optLong("crc_ok")} / ${n.optLong("crc_bad")}",
            ))
        } else {
            Facts(listOf(
                R.string.call_f_mode to m.text("mode"), R.string.call_network to m.text("mcc")?.let { "MCC $it  MNC ${m.text("mnc") ?: "?"}" }, R.string.call_f_colour to m.text("cc"), R.string.call_f_area to m.text("la"),
                R.string.call_f_downlink to m.double("dl_freq_hz")?.let { mhz(it, 4) + " MHz" }, R.string.call_f_encryption to flag(m, "encryption"), R.string.call_f_voice_service to flag(m, "voice_service"),
                R.string.call_f_level to db(m, "level_db"), R.string.call_f_quality to String.format(Locale.US, "%.0f %%", m.optDouble("quality", 0.0) * 100),
                R.string.call_f_offset to hz(m, "freq_error_hz"), R.string.call_f_bursts to "${m.optLong("bursts_ok")} / ${m.optLong("bursts_bad")}", R.string.call_f_voice_slots to m.text("traffic_slots"),
            ))
        }
    }
    if (s.carriers.isNotEmpty()) {
        Text(stringResource(R.string.call_f_carriers), Modifier.padding(top = 8.dp), fontSize = 12.sp, color = Accent)
        FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) { for (f in s.carriers) FilterChip(false, { Radio.tune(f.toDouble()) }, { Text(mhz(f.toDouble(), 4), fontSize = 12.sp) }) }
    }
}

@Composable
private fun NameDialog(key: String, book: CallBook, close: () -> Unit) {
    var text by rememberSaveable { mutableStateOf(book.names[key].orEmpty()) }
    val group = " g " in key
    AlertDialog(close, title = { Text(stringResource(if (group) R.string.call_name_group else R.string.call_name_radio)) },
        confirmButton = { TextButton({ Calls.name(key, text); close() }) { Text(stringResource(R.string.accept)) } },
        dismissButton = { TextButton(close) { Text(stringResource(R.string.cancel)) } },
        text = { OutlinedTextField(text, { text = it.take(40) }, label = { Text(key.substringAfterLast(' ')) }, singleLine = true) })
}

@Composable
private fun StorageDialog(app: AppId, book: CallBook, kept: Boolean, close: () -> Unit) {
    val context = LocalContext.current
    var asked by rememberSaveable { mutableIntStateOf(0) }
    AlertDialog(close, title = { Text(stringResource(R.string.call_history)) }, confirmButton = { TextButton(close) { Text(stringResource(R.string.call_close)) } },
        text = {
            Column {
                Text(stringResource(R.string.call_history_help), fontSize = 13.sp)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) { for (m in Calls.LENGTHS) FilterChip(book.minutes == m, { Calls.setMinutes(m) }, { Text(stringResource(R.string.call_minutes, m)) }) }
                TextButton({ Calls.shareTable(app, context); close() }) { Text(stringResource(R.string.call_export_table)) }
                // A second tap on the same button, now red, does it.
                fun erase(n: Int) { if (asked != n) asked = n else { Calls.eraseAll(app, n == 2); Feeds.clearVoice(app); close() } }
                TextButton({ erase(1) }) { Text(stringResource(R.string.call_erase_calls) + if (asked == 1) "  ?" else "", color = if (asked == 1) Red else Accent) }
                if (kept) TextButton({ erase(2) }) { Text(stringResource(R.string.call_erase_kept) + if (asked == 2) "  ?" else "", color = if (asked == 2) Red else Accent) }
            }
        })
}
