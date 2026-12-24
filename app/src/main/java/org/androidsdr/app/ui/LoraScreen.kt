package org.androidsdr.app.ui

import androidx.annotation.StringRes
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilterChip
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.repeatOnLifecycle
import java.text.DateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt
import kotlinx.coroutines.delay
import org.androidsdr.app.AppId
import org.androidsdr.app.Feeds
import org.androidsdr.app.History
import org.androidsdr.app.Lora
import org.androidsdr.app.LoraPacket
import org.androidsdr.app.LoraState
import org.androidsdr.app.MeshChoice
import org.androidsdr.app.MeshNode
import org.androidsdr.app.Phase
import org.androidsdr.app.R
import org.androidsdr.app.RadioState
import org.androidsdr.app.Target
import org.androidsdr.app.objects
import org.androidsdr.app.text
import org.json.JSONObject

private enum class LoraTab(@param:StringRes val title: Int) { PACKETS(R.string.packets), WAN(R.string.lora_wan), MESH(R.string.lora_mesh), TOOLS(R.string.lora_tools) }
private enum class LoraLook(@param:StringRes val title: Int) { SPECTRUM(R.string.lora_look_spectrum), CHANNEL(R.string.lora_look_channel), CHIRPS(R.string.lora_look_chirps), MAP(R.string.lora_look_map) }

/** [network]: "" = all. [who]: part of an address. */
data class LoraFilter(val network: String = "", val who: String = "", val good: Boolean = false, val direction: Int = 0) {
    fun takes(p: LoraPacket): Boolean = (network.isEmpty() || p.network == network) && (!good || p.crcOk == true) &&
        (direction == 0 || (p.wan?.optBoolean("uplink", !p.inverted) ?: !p.inverted) == (direction == 1)) &&
        (who.isEmpty() || listOfNotNull(p.device, p.wan?.text("join_eui"), p.header?.text("sender_str"), p.header?.text("dest_str")).any { it.contains(who.removePrefix("0x").removePrefix("!"), true) })
}

fun packetInfo(p: LoraPacket): String = DateFormat.getTimeInstance(DateFormat.MEDIUM).format(Date(p.time)) +
    String.format(Locale.US, "  %.4f MHz  SF%d  %.0f dB  %d B", p.freq / 1e6, p.sf, p.snr, p.length) + if (p.inverted) "  ▼" else ""

@Composable
fun ColumnScope.LoraScreen(radio: RadioState) {
    val s by Lora.state.collectAsStateWithLifecycle()
    val at = History.past.collectAsStateWithLifecycle().value.at
    val packets = remember(s.packets, at) { if (at == null) s.packets else s.packets.filter { it.time <= at } }
    var tab by rememberSaveable { mutableStateOf(LoraTab.PACKETS) }
    var look by rememberSaveable { mutableStateOf(LoraLook.SPECTRUM) }
    var picked by rememberSaveable { mutableStateOf<Long?>(null) }
    var node by rememberSaveable { mutableStateOf<String?>(null) }
    var tuning by rememberSaveable { mutableStateOf(false) }
    var keys by rememberSaveable { mutableStateOf(false) }
    var filter by remember { mutableStateOf(LoraFilter()) }
    s.packets.find { it.id == picked }?.let { return LoraPacketScreen(it) { picked = null } }
    val nodes = remember(packets, at) { Lora.nodes(packets, at ?: System.currentTimeMillis()) }

    Panes(0.4f, {
        if (s.plan.isEmpty()) Dial(radio)
        Row(Modifier.fillMaxWidth().clickable { tuning = true }.padding(horizontal = 16.dp, vertical = 6.dp)) { Text(receiving(s) + "  ▾", fontSize = 13.sp, color = Accent, maxLines = 2) }
        FlowRow(Modifier.padding(horizontal = 12.dp), Arrangement.spacedBy(6.dp)) { for (t in LoraTab.entries) FilterChip(tab == t, { tab = t }, { Text(stringResource(t.title), fontSize = 13.sp) }) }
    }, {
        PastBar(s.packets.takeIf { it.isNotEmpty() }?.let { it.last().time to System.currentTimeMillis() }, s.packets.take(300).map { it.time })
        when (tab) {
            LoraTab.PACKETS -> PacketsPane(s, packets, filter, { filter = it }) { picked = it }
            LoraTab.WAN -> WanPane(s, packets, { keys = true }, { filter = LoraFilter("lorawan", it); tab = LoraTab.PACKETS }) { picked = it }
            LoraTab.MESH -> MeshPane(s, packets, nodes, node, { keys = true }, { node = it; if (it != null) look = LoraLook.MAP }) { picked = it }
            LoraTab.TOOLS -> ToolsPane(radio, s, packets)
        }
    }) {
        Box(Modifier.fillMaxSize().clipToBounds()) {
            when (look) {
                LoraLook.SPECTRUM -> Spectrum(radio)
                LoraLook.CHANNEL -> { KeepLive(); Channel() }
                LoraLook.CHIRPS -> { KeepLive(); ChirpPane(null, null) {} }
                LoraLook.MAP -> NodeMap(nodes, node) { node = it; tab = LoraTab.MESH }
            }
            Row(Modifier.align(if (look == LoraLook.CHIRPS) Alignment.BottomStart else Alignment.TopStart).padding(bottom = if (look == LoraLook.CHIRPS) 18.dp else 0.dp)) {
                for (l in LoraLook.entries) Text(stringResource(l.title), Modifier.padding(3.dp).background(if (l == look) Accent.copy(alpha = 0.35f) else Colors.surface.copy(alpha = 0.75f), RoundedCornerShape(8.dp))
                    .clickable { look = l }.padding(8.dp, 5.dp), fontSize = 12.sp, maxLines = 1)
            }
        }
    }
    if (tuning) TuningDialog(radio, s) { tuning = false }
    if (keys) KeysDialog(s, packets) { keys = false }
}

/** What the receiver looks for, in a line. */
@Composable
private fun receiving(s: LoraState): String {
    val what = if (s.plan.isNotEmpty()) Lora.plans.find { it.id.equals(s.plan, true) }?.name ?: s.plan
        else if (s.mesh) "Meshtastic ${s.choice.region} · ${s.choice.name.ifEmpty { s.choice.preset }}" else stringResource(R.string.one_channel)
    return listOfNotNull(what, "${s.width / 1000} kHz", if (s.sf == 0) "SF7–12" else "SF${s.sf}", s.sync.takeIf { it.isNotEmpty() }?.let { "0x$it" },
        when (s.direction) { "1" -> stringResource(R.string.lora_down); "both" -> "▲▼"; else -> null }, if (s.implicit.isNotEmpty()) stringResource(R.string.lora_implicit) else null).joinToString(" · ")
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
fun PacketRow(p: LoraPacket, open: (Long) -> Unit) = Column(Modifier.testTag("packet").fillMaxWidth().clickable { open(p.id) }.padding(12.dp, 5.dp)) {
    Text(p.text?.let { "“$it”  " }.orEmpty() + p.summary, fontSize = 14.sp, color = if (p.good) Color.White else Bad, maxLines = 2)
    Text(packetInfo(p), fontSize = 12.sp, color = Color.LightGray)
}

@Composable
private fun ColumnScope.PacketsPane(s: LoraState, packets: List<LoraPacket>, f: LoraFilter, set: (LoraFilter) -> Unit, open: (Long) -> Unit) {
    val context = LocalContext.current
    var menu by remember { mutableStateOf(false) }
    var more by rememberSaveable { mutableStateOf(false) }
    val shown = remember(packets, f) { packets.filter(f::takes) }
    val c = s.status?.optJSONObject("counters")
    Row(Modifier.fillMaxWidth().padding(start = 16.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(stringResource(R.string.lora_stats, c?.optInt("packets") ?: packets.size, c?.optInt("crc_ok") ?: packets.count { it.crcOk == true }, ((s.status?.optDouble("activity", 0.0) ?: 0.0) * 100).roundToInt()),
            Modifier.weight(1f), fontSize = 12.sp)
        TextButton({ more = !more }) { Text(stringResource(R.string.lora_filter) + if (f != LoraFilter()) " ●" else "", fontSize = 12.sp) }
        Box {
            TextButton({ menu = true }) { Text("☰") }
            DropdownMenu(menu, { menu = false }) {
                DropdownMenuItem({ Text(stringResource(R.string.lora_share) + " CSV") }, { menu = false; Lora.shareCsv(context, shown) })
                DropdownMenuItem({ Text(stringResource(R.string.lora_share) + " JSON") }, { menu = false; Lora.shareJson(context, shown) })
                DropdownMenuItem({ Text(stringResource(R.string.clear)) }, { menu = false; Lora.clear() })
            }
        }
    }
    if (more) {
        FlowRow(Modifier.padding(horizontal = 12.dp), Arrangement.spacedBy(6.dp)) {
            for ((id, name) in listOf("lorawan" to "LoRaWAN", "meshtastic" to "Meshtastic", "unknown" to stringResource(R.string.lora_other)))
                FilterChip(f.network == id, { set(f.copy(network = if (f.network == id) "" else id)) }, { Text(name, fontSize = 12.sp) })
            FilterChip(f.good, { set(f.copy(good = !f.good)) }, { Text(stringResource(R.string.lora_crc_right), fontSize = 12.sp) })
            FilterChip(f.direction == 1, { set(f.copy(direction = if (f.direction == 1) 0 else 1)) }, { Text(stringResource(R.string.lora_up), fontSize = 12.sp) })
            FilterChip(f.direction == 2, { set(f.copy(direction = if (f.direction == 2) 0 else 2)) }, { Text(stringResource(R.string.lora_down), fontSize = 12.sp) })
        }
        OutlinedTextField(f.who, { set(f.copy(who = it.trim())) }, Modifier.fillMaxWidth().padding(horizontal = 12.dp), label = { Text(stringResource(R.string.lora_filter_who), fontSize = 11.sp) }, singleLine = true)
    }
    LazyColumn(Modifier.weight(1f).fillMaxWidth()) {
        if (shown.isEmpty()) item { Text(stringResource(R.string.no_packets), Modifier.padding(16.dp), color = Color.Gray) }
        items(shown, key = { it.id }) { PacketRow(it, open) }
    }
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
            FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) { for (k in Kind.entries) FilterChip(kind == k, { kind = k; if (k == Kind.CHANNEL) Lora.oneChannel() }, { Text(stringResource(k.title), fontSize = 12.sp) }) }
            when (kind) {
                Kind.PLAN -> PlanSettings(s, close)
                Kind.MESH -> MeshSettings(radio, s)
                Kind.CHANNEL -> {
                    Hint(radio, s)
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) { for (b in Lora.BANDWIDTHS) FilterChip(s.bw == b, { Lora.set { it.copy(bw = b) } }, { Text("${b / 1000} kHz", fontSize = 12.sp) }) }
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
    @Composable fun Row(name: Int, options: List<Pair<String, String>>, value: String, set: (String) -> Unit) {
        Text(stringResource(name), Modifier.padding(top = 8.dp), fontSize = 12.sp, color = Accent, fontWeight = FontWeight.Bold)
        FlowRow(horizontalArrangement = Arrangement.spacedBy(5.dp)) { for ((v, t) in options) FilterChip(value == v, { set(v) }, { Text(t, fontSize = 12.sp) }) }
    }
    val auto = stringResource(R.string.auto)
    Row(R.string.lora_spreading, listOf("0" to auto) + (7..12).map { "$it" to "SF$it" }, "${s.sf}") { v -> Lora.set { it.copy(sf = v.toInt()) } }
    Row(R.string.lora_direction, listOf("0" to stringResource(R.string.lora_up), "1" to stringResource(R.string.lora_down), "both" to stringResource(R.string.lora_both)), s.direction) { v -> Lora.set { it.copy(direction = v) } }
    Row(R.string.lora_sync, listOf("" to stringResource(R.string.lora_any), "34" to "0x34 LoRaWAN", "12" to "0x12", "2B" to "0x2B Meshtastic"), s.sync) { v -> Lora.set { it.copy(sync = v) } }
    var own by remember { mutableStateOf(s.sync) }
    OutlinedTextField(own, { t -> own = t.removePrefix("0x").filter { it in "0123456789abcdefABCDEF" }.take(2).uppercase(Locale.US); if (own.length != 1) Lora.set { it.copy(sync = own) } },
        label = { Text(stringResource(R.string.lora_sync) + " (hex)", fontSize = 11.sp) }, singleLine = true)
    Row(R.string.lora_ldro, listOf("auto" to auto, "1" to yes(true), "0" to yes(false)), s.ldro) { v -> Lora.set { it.copy(ldro = v) } }
    val parts = s.implicit.split(",").mapNotNull { it.toIntOrNull() }.takeIf { it.size == 3 }
    fun implicit(length: Int, cr: Int, crc: Int) = Lora.set { it.copy(implicit = "${length.coerceIn(1, 255)},$cr,$crc") }
    Row(R.string.lora_header, listOf("0" to stringResource(R.string.lora_explicit), "1" to stringResource(R.string.lora_implicit)), if (parts == null) "0" else "1") { v ->
        if (v == "0") Lora.set { it.copy(implicit = "") } else if (parts == null) implicit(20, 1, 1)
    }
    if (parts != null) FlowRow(horizontalArrangement = Arrangement.spacedBy(5.dp)) {
        val (length, cr, crc) = parts
        NumberField(stringResource(R.string.lora_length), length, { implicit(it, cr, crc) })
        for (v in 1..4) FilterChip(cr == v, { implicit(length, v, crc) }, { Text("4/${4 + v}", fontSize = 12.sp) }, Modifier.align(Alignment.CenterVertically))
        FilterChip(crc == 1, { implicit(length, cr, 1 - crc) }, { Text("CRC", fontSize = 12.sp) }, Modifier.align(Alignment.CenterVertically))
    }
}
