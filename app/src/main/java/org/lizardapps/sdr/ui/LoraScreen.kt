package org.lizardapps.sdr.ui

import androidx.compose.runtime.saveable.listSaver
import androidx.compose.material3.OutlinedButton
import androidx.compose.foundation.layout.offset
import androidx.core.content.edit
import android.content.Context
import androidx.annotation.StringRes
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.LocalMinimumInteractiveComponentSize
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.repeatOnLifecycle
import java.util.Locale
import kotlin.math.abs
import kotlinx.coroutines.delay
import org.lizardapps.sdr.AppId
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.History
import org.lizardapps.sdr.Lora
import org.lizardapps.sdr.LoraPacket
import org.lizardapps.sdr.LoraState
import org.lizardapps.sdr.MeshChoice
import org.lizardapps.sdr.MeshNode
import org.lizardapps.sdr.Phase
import org.lizardapps.sdr.R
import org.lizardapps.sdr.RadioState
import org.lizardapps.sdr.Target
import org.lizardapps.sdr.objects
import org.lizardapps.sdr.text
import org.json.JSONObject

private enum class LoraTab(@param:StringRes val title: Int) { PACKETS(R.string.packets), WAN(R.string.lora_wan), MESH(R.string.lora_mesh), TOOLS(R.string.lora_tools) }
private enum class LoraLook(@param:StringRes val title: Int) { SPECTRUM(R.string.lora_look_spectrum), CHANNEL(R.string.lora_look_channel), CHIRPS(R.string.lora_look_chirps), HOPS(R.string.fhss_look), MAP(R.string.lora_look_map) }

/** [network]: "" = all. [who]: part of an address. [direction]: 0 all, 1 up, 2 down. [modulation]: 0 all, 1 LoRa, 2 LR-FHSS. */
data class LoraFilter(val network: String = "", val who: String = "", val good: Boolean = false, val direction: Int = 0, val modulation: Int = 0) {
    fun takes(p: LoraPacket): Boolean = (network.isEmpty() || p.network == network) && (!good || p.crcOk == true) && (modulation == 0 || p.hopping == (modulation == 2)) &&
        (direction == 0 || (p.wan?.optBoolean("uplink", !p.inverted) ?: !p.inverted) == (direction == 1)) &&
        (who.isEmpty() || listOfNotNull(p.device, p.wan?.text("join_eui"), p.header?.text("sender_str"), p.header?.text("dest_str")).any { it.contains(who.removePrefix("0x").removePrefix("!"), true) })
}

private val FilterSaver = listSaver<LoraFilter, Any>({ listOf(it.network, it.who, it.good, it.direction, it.modulation) },
    { LoraFilter(it[0] as String, it[1] as String, it[2] as Boolean, it[3] as Int, it[4] as Int) })

/** What is seldom changed, folded away with a line that says how it is set. Whether it is open is remembered. */
@Composable
fun MoreOptions(key: String, summary: String, modifier: Modifier = Modifier, content: @Composable ColumnScope.() -> Unit) {
    val context = LocalContext.current
    val prefs = remember { context.getSharedPreferences("ui", Context.MODE_PRIVATE) }
    var open by remember { mutableStateOf(prefs.getBoolean("more_$key", false)) }
    Column(modifier.fillMaxWidth()) {
        OutlinedButton({ open = !open; prefs.edit { putBoolean("more_$key", open) } }, Modifier.padding(top = 8.dp)) { Text(stringResource(R.string.home_more) + if (open) " ▴" else " ▾", fontSize = 13.sp) }
        if (open) content() else Text(summary, Modifier.padding(top = 2.dp), fontSize = 12.sp, color = Dim)
    }
}

@Composable
fun ColumnScope.LoraScreen(radio: RadioState) {
    val s by Lora.state.collectAsStateWithLifecycle()
    val at = History.past.collectAsStateWithLifecycle().value.at
    val packets = remember(s.packets, at) { s.packets.filter { at == null || it.time <= at }.sortedByDescending { it.time } }         // they arrive when they end
    var tab by rememberSaveable { mutableStateOf(LoraTab.PACKETS) }
    var look by rememberSaveable { mutableStateOf(LoraLook.SPECTRUM) }
    var picked by rememberSaveable { mutableStateOf<Long?>(null) }
    var node by rememberSaveable { mutableStateOf<String?>(null) }
    var tuning by rememberSaveable { mutableStateOf(false) }
    var keys by rememberSaveable { mutableStateOf(false) }
    var filter by rememberSaveable(stateSaver = FilterSaver) { mutableStateOf(LoraFilter()) }
    s.packets.find { it.id == picked }?.let { return LoraPacketScreen(it, packets.filter { p -> p.id == picked || filter.takes(p) }, { picked = it }) { picked = null } }
    val nodes = remember(packets, at) { Lora.nodes(packets, at ?: System.currentTimeMillis()) }

    val channels = loraChannels(s, radio, packets, at)
    val plan = s.plan.isNotEmpty()
    Panes(0.45f, {
        val kind = if (plan) Kind.PLAN else if (s.mesh) Kind.MESH else Kind.CHANNEL
        Segments(listOf(Kind.PLAN to stringResource(R.string.lora_all_channels), Kind.CHANNEL to stringResource(R.string.one_channel), Kind.MESH to stringResource(R.string.lora_mesh)), kind, Modifier.padding(horizontal = 8.dp)) {
            if (it != kind) when (it) {
                Kind.PLAN -> Lora.allChannels()
                Kind.CHANNEL -> Lora.oneChannel()
                Kind.MESH -> if (!Lora.useMesh(s.choice)) tuning = true
            }
        }
        if (kind == Kind.CHANNEL) Dial(radio, true)
        Row(Modifier.fillMaxWidth().clickable { tuning = true }.padding(horizontal = 14.dp, vertical = 7.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
            Text(receiving(s), Modifier.weight(1f), fontSize = 12.sp, lineHeight = 15.sp, maxLines = 2, color = Color.LightGray)
            Text(stringResource(R.string.lora_change) + " ▾", fontSize = 13.sp, color = Accent, fontWeight = FontWeight.Bold)
        }
    }, {
        PastBar(s.packets.takeIf { it.isNotEmpty() }?.let { it.last().time to System.currentTimeMillis() }, s.packets.take(300).map { it.time }, true)
        Column(Modifier.weight(1f).padding(8.dp, 2.dp).panel()) {
        Tabs(LoraTab.entries.map { it to stringResource(it.title) }, tab, count = { packets.size.takeIf { _ -> it == LoraTab.PACKETS && !wide() } }) { tab = it }
        when (tab) {
            LoraTab.PACKETS -> PacketsPane(s, packets, filter, { filter = it }) { picked = it }
            LoraTab.WAN -> WanPane(s, packets, { keys = true }, { filter = LoraFilter("lorawan", it); tab = LoraTab.PACKETS }) { picked = it }
            LoraTab.MESH -> MeshPane(s, packets, nodes, node, { keys = true }, { node = it; if (it != null) look = LoraLook.MAP }) { picked = it }
            LoraTab.TOOLS -> ToolsPane(radio, s, packets)
        }
        }
    }) {
        Column(Modifier.padding(8.dp, 2.dp).panel()) {
        Tabs(LoraLook.entries.map { it to stringResource(it.title) }, look) { look = it }
        Box(Modifier.weight(1f).fillMaxWidth().clipToBounds()) {
            when (look) {
                LoraLook.SPECTRUM -> Spectrum(radio, loraMarks(s, channels, at == null), plan, if (!plan) null else { f -> channels.indices.minByOrNull { abs(channels[it].freq - f) }?.let(Lora::look) })
                LoraLook.CHANNEL -> { KeepLive(); Channel() }
                LoraLook.CHIRPS -> { KeepLive(); ChirpPane(null, null) {} }
                LoraLook.HOPS -> HopsLive(s)
                LoraLook.MAP -> NodeMap(nodes, node) { node = it; tab = LoraTab.MESH }
            }
        }
        // A touch takes the live views to that channel, until something arrives in another one.
        if (plan) ChannelBoxes(channels, s.status?.optInt("shown", -1)?.takeIf { look == LoraLook.CHANNEL || look == LoraLook.CHIRPS }) {
            Lora.look(it)
            if (look == LoraLook.SPECTRUM || look == LoraLook.MAP) look = LoraLook.CHANNEL
        }
        }
    }
    if (tuning) TuningDialog(radio, s) { tuning = false }
    if (keys) KeysDialog(s, packets) { keys = false }
}

/** What the receiver looks for, in a line. */
@Composable
private fun receiving(s: LoraState): String {
    val what = if (s.plan.isNotEmpty()) (Lora.plans.find { it.id.equals(s.plan, true) }?.name ?: s.plan).replace("channels", stringResource(R.string.lora_channels).lowercase())
        else if (s.mesh) "Meshtastic ${s.choice.region} · ${s.choice.name.ifEmpty { s.choice.preset }}" else stringResource(R.string.one_channel)
    return listOfNotNull(what, Lora.slot(s.choice)?.takeIf { s.mesh }?.let { String.format(Locale.US, "%.3f MHz", it.freq / 1e6) }, "${s.width / 1000} kHz", if (s.sf == 0) "SF7–12" else "SF${s.sf}", s.sync.takeIf { it.isNotEmpty() }?.let { "0x$it" },
        when (s.direction) { "1" -> stringResource(R.string.lora_down); "both" -> "▲▼"; else -> null }, if (s.implicit.isNotEmpty()) stringResource(R.string.lora_implicit) else null, "LR-FHSS".takeIf { s.fhss }).joinToString(" · ")
}

@Composable
private fun KeepLive() = DisposableEffect(Unit) {
    Lora.setLive(true)
    onDispose { Lora.setLive(false) }
}

@Composable
private fun Channel() {
    var view by remember { mutableStateOf<LiveView?>(null) }
    val owner = LocalLifecycleOwner.current
    AndroidView({ c -> LiveView(c).also { view = it } }, Modifier.fillMaxSize())
    LaunchedEffect(view, owner) {
        val v = view ?: return@LaunchedEffect
        owner.lifecycle.repeatOnLifecycle(Lifecycle.State.STARTED) {
            var since = 0L
            var run = -1L
            while (true) {
                val a = Lora.ask("live", "since=$since;run=$run")
                since = a.json.getLong("since")
                run = a.json.getLong("run")
                if (a.json.getInt("lines") > 0) v.add(a)
                delay(100)
            }
        }
    }
}

@Composable
private fun NodeMap(nodes: List<MeshNode>, selected: String?, select: (String?) -> Unit) {
    val home by Feeds.home.collectAsStateWithLifecycle()
    val now = System.currentTimeMillis()
    val targets = remember(nodes) {
        nodes.filter { it.lat != null }.map { Target(it.id, it.name, it.lat, it.lon, null, JSONObject().put("symbol", "/n").put("age_pos", (now - it.last) / 1000.0), it.trail.toList()) }
    }
    AndroidView({ c -> MapView(c).also { v -> v.app = AppId.APRS } }, Modifier.fillMaxSize()) {
        it.onSelect = select
        it.targets = targets
        it.home = home
        it.selected = selected
    }
    if (targets.isEmpty()) Box(Modifier.fillMaxSize(), Alignment.Center) { Text(stringResource(R.string.lora_no_positions), Modifier.background(Colors.surface.copy(alpha = 0.8f)).padding(12.dp), fontSize = 13.sp) }
}

// ------------------------------------------------------------------ packets

@Composable
private fun ColumnScope.PacketsPane(s: LoraState, packets: List<LoraPacket>, f: LoraFilter, set: (LoraFilter) -> Unit, open: (Long) -> Unit) {
    val context = LocalContext.current
    var menu by remember { mutableStateOf(false) }
    var more by rememberSaveable { mutableStateOf(false) }
    val shown = remember(packets, f) { packets.filter(f::takes) }
    CompositionLocalProvider(LocalMinimumInteractiveComponentSize provides 36.dp) { Row(Modifier.fillMaxWidth().height(36.dp).padding(start = 10.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(stringResource(R.string.lora_right_of, packets.count { it.crcOk == true }, packets.size), Modifier.weight(1f), fontSize = 12.sp, color = Dim, maxLines = 1)
        TextButton({ more = true }) { Text(stringResource(R.string.lora_filter) + " ▾", fontSize = 12.sp) }
        Box {
            TextButton({ menu = true }) { Text(stringResource(R.string.lora_share) + " ▾", fontSize = 12.sp) }
            DropdownMenu(menu, { menu = false }) {
                DropdownMenuItem({ Text(stringResource(R.string.lora_share) + " CSV") }, { menu = false; Lora.shareCsv(context, shown) })
                DropdownMenuItem({ Text(stringResource(R.string.lora_share) + " JSON") }, { menu = false; Lora.shareJson(context, shown) })
                DropdownMenuItem({ Text(stringResource(R.string.clear)) }, { menu = false; Lora.clear() })
            }
        }
    } }
    val networks = listOf("lorawan" to "LoRaWAN", "meshtastic" to "Meshtastic", "unknown" to stringResource(R.string.lora_other))
    if (f != LoraFilter()) Row(Modifier.fillMaxWidth().padding(start = 16.dp, end = 4.dp), verticalAlignment = Alignment.CenterVertically) {
        val set_ = listOfNotNull(networks.find { it.first == f.network }?.second, stringResource(R.string.lora_crc_right).takeIf { f.good }, stringResource(R.string.lora_up).takeIf { f.direction == 1 },
            stringResource(R.string.lora_down).takeIf { f.direction == 2 }, listOf(null, "LoRa", "LR-FHSS")[f.modulation], f.who.takeIf { it.isNotEmpty() })
        Text(stringResource(R.string.lora_showing, set_.joinToString(" · ")), Modifier.weight(1f), fontSize = 12.sp, color = Accent)
        TextButton({ set(LoraFilter()) }) { Text(stringResource(R.string.lora_show_all), fontSize = 12.sp) }
    }
    PacketHead()
    val list = rememberLazyListState()
    // The list keeps its place by the packet that is first in sight: at the top, the new ones would stay hidden over it.
    var newest by remember { mutableStateOf(true) }                  // until the list is scrolled away from its top
    LaunchedEffect(list) { snapshotFlow { list.isScrollInProgress }.collect { if (!it) newest = list.firstVisibleItemIndex == 0 } }
    LaunchedEffect(shown.firstOrNull()?.id) { if (newest && !list.isScrollInProgress) list.scrollToItem(0) }
    val now = s.status?.optDouble("t", 0.0)?.let { (it * 1000).toLong() } ?: 0
    LazyColumn(Modifier.weight(1f).fillMaxWidth(), list) {
        if (shown.isEmpty()) item { Text(stringResource(R.string.lora_empty), Modifier.padding(16.dp), color = Dim, fontSize = 13.sp) }
        items(shown, key = { it.id }) { PacketRow(it, isFresh(it, now), open) }
    }
    // A dialog: under the picture there is no room for all this.
    if (more) AlertDialog({ more = false }, title = { Text(stringResource(R.string.lora_filter)) },
        confirmButton = { TextButton({ more = false }) { Text(stringResource(R.string.close)) } },
        dismissButton = { TextButton({ set(LoraFilter()) }, enabled = f != LoraFilter()) { Text(stringResource(R.string.lora_show_all)) } },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                val flush = Modifier.offset(x = (-12).dp)
                ChipRow(flush, title = stringResource(R.string.lora_network)) { for ((id, name) in networks) SmallChip(name, f.network == id) { set(f.copy(network = if (f.network == id) "" else id)) } }
                ChipRow(flush, title = stringResource(R.string.lora_direction)) {
                    SmallChip(stringResource(R.string.lora_up), f.direction == 1) { set(f.copy(direction = if (f.direction == 1) 0 else 1)) }
                    SmallChip(stringResource(R.string.lora_down), f.direction == 2) { set(f.copy(direction = if (f.direction == 2) 0 else 2)) }
                }
                ChipRow(flush, title = stringResource(R.string.lora_modulation)) {
                    for ((i, name) in listOf(1 to "LoRa", 2 to "LR-FHSS")) SmallChip(name, f.modulation == i) { set(f.copy(modulation = if (f.modulation == i) 0 else i)) }
                }
                ChipRow(flush, title = stringResource(R.string.lora_checksum)) { SmallChip(stringResource(R.string.lora_crc_right), f.good) { set(f.copy(good = !f.good)) } }
                OutlinedTextField(f.who, { set(f.copy(who = it.trim())) }, Modifier.fillMaxWidth(), label = { Text(stringResource(R.string.lora_filter_who), fontSize = 11.sp) }, singleLine = true)
            }
        })
}

// ------------------------------------------------------------------ what to receive

@Composable
fun Choice(name: String, options: List<Pair<String, String>>, value: String, set: (String) -> Unit) {
    var open by remember { mutableStateOf(false) }
    Box {
        Row(Modifier.fillMaxWidth().clickable { open = true }.padding(vertical = 8.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(name, Modifier.weight(0.35f), fontSize = 12.sp, color = Dim)
            Text((options.find { it.first == value }?.second ?: value) + "  ▾", Modifier.weight(0.65f), fontSize = 13.sp)
        }
        DropdownMenu(open, { open = false }, Modifier.heightIn(max = 420.dp)) { for ((id, text) in options) DropdownMenuItem({ Text(text, fontSize = 13.sp) }, { open = false; set(id) }) }
    }
}

private enum class Kind(@param:StringRes val title: Int) { PLAN(R.string.lora_wan), MESH(R.string.lora_mesh), CHANNEL(R.string.one_channel) }

@Composable
private fun TuningDialog(radio: RadioState, s: LoraState, close: () -> Unit) {
    var kind by rememberSaveable { mutableStateOf(if (s.plan.isNotEmpty()) Kind.PLAN else if (s.mesh) Kind.MESH else Kind.CHANNEL) }
    AlertDialog(close, title = { Text(stringResource(R.string.lora_receive)) }, confirmButton = { TextButton(close) { Text(stringResource(R.string.close)) } }, text = {
        Column(Modifier.verticalScroll(rememberScrollState())) {
            ChipRow(Modifier.offset(x = (-12).dp)) { for (k in Kind.entries) SmallChip(stringResource(k.title), kind == k) { kind = k; if (k == Kind.CHANNEL) Lora.oneChannel() } }
            when (kind) {
                Kind.PLAN -> PlanSettings(s, close)
                Kind.MESH -> MeshSettings(radio, s)
                Kind.CHANNEL -> {
                    Hint(radio, s)
                    ChipRow(Modifier.offset(x = (-12).dp), title = stringResource(R.string.bandwidth)) { for (b in Lora.BANDWIDTHS) SmallChip("${b / 1000} kHz", s.bw == b) { Lora.set { it.copy(bw = b) } } }
                }
            }
            Common(s)
        }
    })
}

@Composable
private fun PlanSettings(s: LoraState, close: () -> Unit) {
    Choice(stringResource(R.string.lora_plan), Lora.plans.map { it.id to it.name }, Lora.plans.find { it.id.equals(s.plan, true) }?.id ?: "—") { Lora.usePlan(it) }
    Lora.plans.find { it.id.equals(s.plan, true) }?.let { p ->
        Text(p.channels.joinToString("  ") { "%.4f".format(Locale.US, it / 1e6).trimEnd('0') } + " MHz · " + "%.2f".format(Locale.US, p.rate / 1e6) + " MS/s", fontSize = 12.sp, color = Color.LightGray)
    }
    Text(stringResource(R.string.lora_one_of_plan), Modifier.padding(top = 10.dp), fontSize = 12.sp, color = Accent)
    var region by rememberSaveable { mutableStateOf("EU868") }
    val r = Lora.regions.find { it.id == region } ?: return
    val rx2 = stringResource(R.string.lora_down) + " RX2"
    val channels = remember(region) {
        fun mhz(f: Double) = String.format(Locale.US, "%.4f MHz", f / 1e6)
        (r.up + r.more).map { it to mhz(it) } + (if (r.rx2 > 0) listOf(-r.rx2 to rx2 + " " + mhz(r.rx2)) else emptyList()) +
            (if (r.up125 > 0) List(64) { i -> (r.up125 + i * 0.2e6).let { it to "$i (${i / 8 + 1}) " + mhz(it) } } + List(8) { i -> (r.up500 + i * 1.6e6).let { it to "${64 + i} " + mhz(it) } } +
                List(8) { i -> (r.down500 + i * 0.6e6).let { -it to "▼ $i " + mhz(it) } } else emptyList())
    }
    var channel by rememberSaveable(region) { mutableStateOf(channels[0].first.toString()) }
    var dr by rememberSaveable(region) { mutableStateOf("${r.dr[0][0]}") }
    Choice(stringResource(R.string.lora_region), Lora.regions.map { it.id to it.name }, region) { region = it }
    Choice(stringResource(R.string.lora_channel), channels.map { it.first.toString() to it.second }, channel) { channel = it }
    Choice(stringResource(R.string.lora_data_rate), r.dr.map { "${it[0]}" to "DR${it[0]} · SF${it[1]} / ${it[2]} kHz" }, dr) { dr = it }
    TextButton({
        val d = r.dr.first { "${it[0]}" == dr }
        val f = channel.toDouble()
        Lora.useChannel(abs(f), d[1], d[2] * 1000, f < 0)
        close()
    }) { Text(stringResource(R.string.lora_tune_it)) }
}

@Composable
private fun MeshSettings(radio: RadioState, s: LoraState) {
    var c by remember { mutableStateOf(s.choice) }
    val slot = remember(c) { Lora.slot(c) }
    var bad by remember { mutableStateOf(false) }
    Choice(stringResource(R.string.lora_region), Lora.meshRegions.map { it to it }, c.region) { c = c.copy(region = it, slot = 0) }
    Choice(stringResource(R.string.lora_preset), Lora.presets.map { it.name to "${it.name} · SF${it.sf} / ${if (it.bw % 1000 == 0) "${it.bw / 1000}" else "62.5"} kHz" }, c.preset) { c = c.copy(preset = it, slot = 0) }
    OutlinedTextField(c.name, { c = c.copy(name = it.filter { x -> x != ';' }.take(11), slot = 0) }, Modifier.fillMaxWidth(), label = { Text(stringResource(R.string.lora_channel_name), fontSize = 11.sp) },
        placeholder = { Text(c.preset) }, singleLine = true)
    if (slot != null) Row(verticalAlignment = Alignment.CenterVertically) {
        TextButton({ c = c.copy(slot = if (slot.slot > 1) slot.slot - 1 else slot.slots) }) { Text("−") }
        Text(String.format(Locale.US, "%.4f MHz · slot %d / %d · CR 4/%d", slot.freq / 1e6, slot.slot, slot.slots, 4 + slot.cr), Modifier.weight(1f), fontSize = 12.sp)
        TextButton({ c = c.copy(slot = slot.slot % slot.slots + 1) }) { Text("+") }
    }
    val reachable = slot == null || slot.freq in radio.lowest..radio.highest
    if (!reachable) Text(stringResource(R.string.lora_out_of_reach), fontSize = 12.sp, color = Bad)
    if (bad) Text(stringResource(R.string.lora_too_narrow), fontSize = 12.sp, color = Bad)
    TextButton({ bad = !Lora.useMesh(c) }, enabled = reachable) { Text(stringResource(R.string.lora_tune_it)) }
}

/** What uses the tuned channel, as far as the plans tell. */
@Composable
private fun Hint(radio: RadioState, s: LoraState) {
    val text = remember(radio.vfo, s.bw) {
        val near = { f: Double -> abs(f - radio.vfo) < 5e3 }
        val wan = Lora.regions.filter { r -> (r.up + r.more + r.rx2).any(near) || r.up125 > 0 && (0..63).any { near(r.up125 + it * 0.2e6) } }.map { "LoRaWAN ${it.name}" }
        val mesh = Lora.meshRegions.flatMap { r -> Lora.presets.filter { it.bw == s.bw }.filter { p -> Lora.slot(MeshChoice(r, p.name))?.let { near(it.freq) } == true }.map { "Meshtastic $r ${it.name}" } }
        (wan + mesh).joinToString(" · ")
    }
    if (text.isNotEmpty()) Text(stringResource(R.string.lora_matches, text), fontSize = 12.sp, color = Color.LightGray)
}

@Composable
private fun Common(s: LoraState) {
    @Composable fun Row(name: Int, options: List<Pair<String, String>>, value: String, set: (String) -> Unit) =
        ChipRow(Modifier.offset(x = (-12).dp), title = stringResource(name)) { for ((v, t) in options) SmallChip(t, value == v) { set(v) } }
    val auto = stringResource(R.string.auto)
    Row(R.string.lora_spreading, listOf("0" to auto) + (7..12).map { "$it" to "SF$it" }, "${s.sf}") { v -> Lora.set { it.copy(sf = v.toInt()) } }
    val directions = listOf("0" to stringResource(R.string.lora_up), "1" to stringResource(R.string.lora_down), "both" to stringResource(R.string.lora_both))
    val syncs = listOf("" to stringResource(R.string.lora_any), "34" to "0x34 LoRaWAN", "12" to "0x12", "2B" to "0x2B Meshtastic")
    val parts = s.implicit.split(",").mapNotNull { it.toIntOrNull() }.takeIf { it.size == 3 }
    val summary = listOfNotNull(directions.find { it.first == s.direction }?.second, stringResource(R.string.lora_sync) + ": " + (syncs.find { it.first == s.sync }?.second ?: "0x${s.sync}"),
        "LDRO " + if (s.ldro == "auto") auto else yes(s.ldro == "1"), stringResource(if (parts == null) R.string.lora_explicit_header else R.string.lora_implicit), "LR-FHSS: " + if (s.fhss) auto else yes(false)).joinToString(" · ")
    MoreOptions("lora", summary) {
        Row(R.string.lora_direction, directions, s.direction) { v -> Lora.set { it.copy(direction = v) } }
        Row(R.string.lora_sync, syncs, s.sync) { v -> Lora.set { it.copy(sync = v) } }
        var own by remember { mutableStateOf(s.sync) }
        OutlinedTextField(own, { t -> own = t.removePrefix("0x").filter { it in "0123456789abcdefABCDEF" }.take(2).uppercase(Locale.US); if (own.length != 1) Lora.set { it.copy(sync = own) } },
            label = { Text(stringResource(R.string.lora_sync) + " (hex)", fontSize = 11.sp) }, singleLine = true)
        Row(R.string.lora_ldro, listOf("auto" to auto, "1" to yes(true), "0" to yes(false)), s.ldro) { v -> Lora.set { it.copy(ldro = v) } }
        Row(R.string.fhss, listOf("1" to auto, "0" to yes(false)), if (s.fhss) "1" else "0") { v -> Lora.set { it.copy(fhss = v == "1") } }
        Text(stringResource(R.string.fhss_about), fontSize = 12.sp, color = Dim)
        fun implicit(length: Int, cr: Int, crc: Int) = Lora.set { it.copy(implicit = "${length.coerceIn(1, 255)},$cr,$crc") }
        Row(R.string.lora_header, listOf("0" to stringResource(R.string.lora_explicit), "1" to stringResource(R.string.lora_implicit)), if (parts == null) "0" else "1") { v ->
            if (v == "0") Lora.set { it.copy(implicit = "") } else if (parts == null) implicit(20, 1, 1)
        }
        if (parts != null) {
            val (length, cr, crc) = parts
            NumberField(stringResource(R.string.lora_length), length, { implicit(it, cr, crc) })
            ChipRow(Modifier.offset(x = (-12).dp), title = stringResource(R.string.lora_coding)) {
                for (v in 1..4) SmallChip("4/${4 + v}", cr == v) { implicit(length, v, crc) }
                SmallChip("CRC", crc == 1) { implicit(length, cr, 1 - crc) }
            }
        }
    }
}
