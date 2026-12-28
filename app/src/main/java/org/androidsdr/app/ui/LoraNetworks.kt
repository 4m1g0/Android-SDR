package org.androidsdr.app.ui

import androidx.compose.material3.OutlinedButton
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.PaddingValues
import androidx.annotation.StringRes
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshots.SnapshotStateList
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.text.DateFormat
import java.util.Date
import java.util.Locale
import kotlinx.coroutines.launch
import org.androidsdr.app.Lora
import org.androidsdr.app.LoraPacket
import org.androidsdr.app.LoraState
import org.androidsdr.app.MeshNode
import org.androidsdr.app.R
import org.androidsdr.app.objects
import org.androidsdr.app.text
import org.json.JSONArray
import org.json.JSONObject

private fun clock(time: Long): String = DateFormat.getTimeInstance(DateFormat.MEDIUM).format(Date(time))

/** An action, apart from the chips that choose what is seen. */
@Composable
private fun Keys(set: Boolean, click: () -> Unit) = OutlinedButton(click, Modifier.height(34.dp), contentPadding = PaddingValues(12.dp, 0.dp)) {
    Text("🔑 " + stringResource(R.string.keys) + if (set) " ●" else "", fontSize = 13.sp)
}

// ------------------------------------------------------------------ LoRaWAN

@Composable
fun ColumnScope.WanPane(s: LoraState, packets: List<LoraPacket>, keys: () -> Unit, filter: (String) -> Unit, open: (Long) -> Unit) {
    val devices = remember(packets) { Lora.devices(packets) }
    var joins by rememberSaveable { mutableStateOf(false) }
    var chosen by rememberSaveable { mutableStateOf<String?>(null) }
    val join = remember(packets) { packets.filter { it.wan?.optString("mtype").orEmpty().startsWith("Join") } }
    ChipRow {
        SmallChip(stringResource(R.string.devices) + " ${devices.size}", !joins) { joins = false }
        SmallChip(stringResource(R.string.lora_joins) + " ${join.size}", joins) { joins = true }
        Keys(s.wanKeys.isNotBlank(), keys)
    }
    LazyColumn(Modifier.weight(1f).fillMaxWidth()) {
        if (joins) {
            if (join.isEmpty()) item { Empty(R.string.lora_no_joins) }
            items(join, key = { it.id }) { PacketRow(it, open = open) }
        } else {
            if (devices.isEmpty()) item { Empty(R.string.lora_no_devices) }
            items(devices, key = { it.id }) { d ->
                val last = d.last!!
                val on = chosen == d.id
                Column(Modifier.fillMaxWidth().background(if (on) Colors.surface else Color.Transparent).clickable { chosen = if (on) null else d.id }.padding(12.dp, 6.dp)) {
                    Row {
                        Text((if (d.join) "⇄ " else "") + d.id, Modifier.weight(1f), fontFamily = FontFamily.Monospace, fontWeight = FontWeight.Bold, fontSize = 14.sp)
                        Text("▲${d.up} ▼${d.down}", fontSize = 13.sp)
                    }
                    Text("${last.rate}  ${fixed(last.snr, 0)} dB  ${clock(last.time)}" + d.counter?.let { "  FCnt $it" }.orEmpty() + if (d.lost > 0) "  " + stringResource(R.string.lora_lost, d.lost) else "", fontSize = 12.sp, color = Color.LightGray)
                    if (!on) return@Column
                    Field(stringResource(R.string.lora_network), d.network ?: "—")
                    Field("MIC", micText(d.mic), micColor(d.mic))
                    if (d.up > 0 && !d.join) Field(stringResource(R.string.lora_loss), String.format(Locale.US, "%.1f %%", 100.0 * d.lost / (d.lost + d.up)))
                    if (d.repeated > 0) Field(stringResource(R.string.lora_repeated), "${d.repeated}")
                    if (d.restarts > 0) Field(stringResource(R.string.lora_restarted), "${d.restarts}")
                    Field(stringResource(R.string.lora_data_rate), d.rates.joinToString(" "))
                    Field("FPort", d.ports.joinToString(" "))
                    d.battery?.let { Field(stringResource(R.string.lora_battery), it) }
                    TextButton({ filter(d.id) }) { Text(stringResource(R.string.lora_its_packets), fontSize = 12.sp) }
                    val recent = remember(packets) { packets.filter { it.device == d.id }.take(5) }
                    for (p in recent) PacketRow(p, open = open)
                }
            }
        }
    }
}

@Composable
private fun Empty(@StringRes text: Int) = Text(stringResource(text), Modifier.padding(16.dp), color = Color.Gray, fontSize = 13.sp)

// ------------------------------------------------------------------ Meshtastic

private enum class MeshPage(@param:StringRes val title: Int) { TEXTS(R.string.messages), NODES(R.string.lora_nodes), ROUTES(R.string.lora_routes) }

@Composable
fun ColumnScope.MeshPane(s: LoraState, packets: List<LoraPacket>, nodes: List<MeshNode>, chosen: String?, keys: () -> Unit, choose: (String?) -> Unit, open: (Long) -> Unit) {
    var page by rememberSaveable { mutableStateOf(MeshPage.TEXTS) }
    var channel by rememberSaveable { mutableStateOf<String?>(null) }
    val names = remember(nodes) { nodes.associate { it.id to it.name } }
    fun name(id: String) = names[id]?.takeIf { it != id }?.let { "$it ($id)" } ?: id
    val texts = remember(packets) { packets.filter { it.decoded?.has("text") == true } }
    val routes = remember(packets) { packets.filter { p -> p.decoded?.let { it.has("route") || it.has("neighbors") || it.has("error_name") || it.has("route_request") || it.has("route_reply") || it.has("snr_towards_db") } == true } }
    ChipRow {
        for (p in MeshPage.entries) SmallChip(stringResource(p.title) + " " + when (p) { MeshPage.TEXTS -> texts.size; MeshPage.NODES -> nodes.size; else -> routes.size }, page == p) { page = p }
        Keys(s.meshKeys.isNotBlank(), keys)
    }
    if (page == MeshPage.TEXTS) {
        val channels = remember(texts) { texts.mapNotNull { it.mesh?.text("channel") }.distinct() }
        if (channels.size > 1) ChipRow(title = stringResource(R.string.lora_only_channel)) { for (c in channels) SmallChip("# $c", channel == c) { channel = if (channel == c) null else c } }
        LazyColumn(Modifier.weight(1f).fillMaxWidth(), reverseLayout = true) {        // as a conversation: the newest at the bottom
            if (texts.isEmpty()) item { Empty(R.string.lora_no_texts) }
            items(texts.filter { channel == null || it.mesh?.text("channel") == channel }, key = { it.id }) { p ->
                val h = p.header!!
                val from = h.optString("sender_str")
                val to = h.optString("dest_str")
                Column(Modifier.fillMaxWidth().padding(12.dp, 4.dp).background(Colors.surface, RoundedCornerShape(12.dp)).clickable { open(p.id) }.padding(10.dp, 6.dp)) {
                    Text(name(from) + if (to == "broadcast") "" else " → ${name(to)}", fontSize = 12.sp, fontWeight = FontWeight.Bold, color = Color.hsv((from.hashCode() and 0xFFFF) % 360f, 0.5f, 1f))
                    Text(p.text.orEmpty(), fontSize = 15.sp)
                    Text("${clock(p.time)}  # ${p.mesh?.text("channel")}" + h.text("hops_away")?.let { "  " + stringResource(R.string.lora_hops) + " $it" }.orEmpty() + "  ${fixed(p.snr, 0)} dB", fontSize = 11.sp, color = Color.Gray)
                }
            }
        }
    } else LazyColumn(Modifier.weight(1f).fillMaxWidth()) {
        if (page == MeshPage.NODES) {
            if (nodes.isEmpty()) item { Empty(R.string.lora_no_nodes) }
            items(nodes, key = { it.id }) { n -> NodeRow(n, chosen == n.id, name("!%08x".format(n.relay)), { choose(if (chosen == n.id) null else n.id) }, packets, open) }
        } else {
            if (routes.isEmpty()) item { Empty(R.string.lora_no_routes) }
            items(routes, key = { it.id }) { p -> RouteRow(p, ::name, open) }
        }
    }
}

@Composable
private fun NodeRow(n: MeshNode, on: Boolean, relay: String, click: () -> Unit, packets: List<LoraPacket>, open: (Long) -> Unit) {
    Column(Modifier.fillMaxWidth().background(if (on) Colors.surface else Color.Transparent).clickable(onClick = click).padding(12.dp, 6.dp)) {
        Row {
            Text(n.name + n.short?.takeIf { it != n.name }?.let { " ($it)" }.orEmpty(), Modifier.weight(1f), fontWeight = FontWeight.Bold, fontSize = 14.sp, maxLines = 1)
            Text(listOfNotNull(if (n.lat != null) "⌖" else null, n.metrics["battery_level"]?.let { if (it > 100) "⚡" else "${fixed(it, 0)} %" }).joinToString(" "), fontSize = 13.sp)
        }
        Text("${n.id}  ${clock(n.last)}  ${fixed(n.snr, 0)} dB" + n.hops?.let { "  " + stringResource(R.string.lora_hops) + " $it" }.orEmpty(), fontSize = 12.sp, color = Color.LightGray)
        if (!on) return@Column
        Field(stringResource(R.string.lora_hardware), listOfNotNull(n.hardware, n.role).joinToString(" · "))
        if (n.lat != null) Field(stringResource(R.string.lora_position), String.format(Locale.US, "%.5f, %.5f", n.lat, n.lon) + n.altitude?.let { " · ${fixed(it, 0)} m" }.orEmpty())
        for ((k, v) in n.metrics) {
            val (name, unit) = METRICS[k] ?: (null to "")
            Field(name?.let { stringResource(it) } ?: k.replace('_', ' '), fixed(v, if (k in listOf("uptime_seconds", "battery_level")) 0 else 2) + unit)
        }
        Field(stringResource(R.string.packets), "${n.packets} · " + stringResource(R.string.lora_per_minute, n.recent / 10.0))
        if (n.relay != 0) Field(stringResource(R.string.lora_relay), "0x%02X".format(n.relay))
        if (n.mqtt) Field("MQTT", yes(true))
        n.port?.let { Field(stringResource(R.string.lora_last_port), it) }
        val recent = remember(packets) { packets.filter { it.header?.optString("sender_str") == n.id }.take(5) }
        for (p in recent) PacketRow(p, open = open)
    }
}

private val METRICS = mapOf("battery_level" to (R.string.lora_battery to " %"), "voltage" to (R.string.lora_voltage to " V"), "channel_utilization" to (R.string.lora_utilization to " %"),
    "air_util_tx" to (R.string.lora_air_tx to " %"), "uptime_seconds" to (R.string.lora_uptime to " s"), "temperature" to (R.string.lora_temperature to " °C"), "relative_humidity" to (R.string.lora_humidity to " %"),
    "barometric_pressure" to (R.string.lora_pressure to " hPa"))

private fun JSONArray?.list() = this?.let { a -> List(a.length()) { a.optString(it) } }.orEmpty()

/** The way that a trace took, with the level at which each node heard the one before; or what a node says of its neighbours. */
@Composable
private fun RouteRow(p: LoraPacket, name: (String) -> String, open: (Long) -> Unit) {
    val d = p.decoded!!
    val from = p.header!!.optString("sender_str")
    val to = p.header!!.optString("dest_str")
    fun way(start: String, r: JSONObject, middle: String, levels: String, end: String): String {
        val snr = r.optJSONArray(levels).list()
        return (r.optJSONArray(middle).list() + end).foldIndexed(name(start)) { i, text, n -> text + " →" + (snr.getOrNull(i)?.toDoubleOrNull()?.let { if (it <= -32) " (?)" else " (${fixed(it)} dB)" } ?: "") + " " + name(n) }
    }
    Column(Modifier.fillMaxWidth().clickable { open(p.id) }.padding(12.dp, 6.dp)) {
        Text(clock(p.time) + "  " + p.mesh!!.getJSONObject("data").optString("portnum_name"), fontSize = 12.sp, color = Accent)
        val reply = p.mesh.getJSONObject("data").has("request_id")
        if (d.has("neighbors")) for (n in d.getJSONArray("neighbors").objects()) Text("${name(from)} ← ${name("!%08x".format(n.optLong("node_id")))}  ${fixed(n.optDouble("snr", 0.0))} dB", fontSize = 13.sp)
        else if (d.has("error_name")) Text("${name(from)} → ${name(to)}: ${d.optString("error_name")}", fontSize = 13.sp)
        else {
            val r = d.optJSONObject("route_reply") ?: d.optJSONObject("route_request") ?: d
            // the answer travels backwards: it goes from the one that was looked for to the one that asked
            Text(if (reply) way(to, r, "route", "snr_towards_db", from) else way(from, r, "route", "snr_towards_db", "… ${name(to)}"), fontSize = 13.sp)
            if (reply && (r.optJSONArray("route_back").list() + r.optJSONArray("snr_back_db").list()).isNotEmpty()) Text(way(from, r, "route_back", "snr_back_db", to), fontSize = 13.sp)
        }
    }
}

// ------------------------------------------------------------------ keys

private val rows = listSaver<SnapshotStateList<List<String>>, List<String>>({ it.toList() }, { SnapshotStateList<List<String>>().apply { addAll(it) } })

/** Sessions (DevAddr, NwkSKey, AppSKey...), AppKeys (key, name) and channels of Meshtastic (name, PSK), one in each line of the settings. */
@Composable
fun KeysDialog(s: LoraState, packets: List<LoraPacket>, close: () -> Unit) {
    fun lines(text: String) = text.lines().map { it.substringBefore('#').trim() }.filter { it.isNotEmpty() }
    fun words(line: String) = line.split(' ', ',', ';', '\t').filter { it.isNotEmpty() }
    fun session(w: List<String>) = w[0].removePrefix("0x").length == 8
    val sessions = rememberSaveable(saver = rows) { mutableStateListOf<List<String>>().apply { addAll(lines(s.wanKeys).map(::words).filter(::session).map { (it + listOf("", "")).take(maxOf(3, it.size)) }) } }
    val apps = rememberSaveable(saver = rows) { mutableStateListOf<List<String>>().apply { addAll(lines(s.wanKeys).map(::words).filter { !session(it) }.map { listOf(it[0], it.drop(1).joinToString(" ")) }) } }
    val mesh = rememberSaveable(saver = rows) { mutableStateListOf<List<String>>().apply { addAll(lines(s.meshKeys).map { l -> l.substringBeforeLast(' ', l).trim().let { n -> listOf(n, if (n == l) "AQ==" else l.substringAfterLast(' ')) } }) } }
    var wrong by remember { mutableStateOf<String?>(null) }
    var busy by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    fun save(then: () -> Unit) {
        val wan = (sessions.filter { it[0].isNotBlank() }.map { r -> r.joinToString(" ") { it.trim().ifEmpty { "-" } } } + apps.filter { it[0].isNotBlank() }.map { "${it[0].trim()} ${it[1].trim()}".trim() }).joinToString("\n")
        val channels = mesh.filter { it[0].isNotBlank() }.joinToString("\n") { "${it[0].trim()} ${it[1].trim().ifEmpty { "AQ==" }}" }
        busy = true
        scope.launch { wrong = Lora.setKeys(wan, channels); busy = false; if (wrong == null) then() }
    }
    AlertDialog(close, title = { Text(stringResource(R.string.keys)) },
        confirmButton = { TextButton({ save(close) }, enabled = !busy) { Text(stringResource(R.string.accept)) } },
        dismissButton = { Row { TextButton({ save {} }, enabled = !busy) { Text(stringResource(R.string.lora_test_keys)) }; TextButton(close) { Text(stringResource(R.string.cancel)) } } },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                Text(stringResource(R.string.lora_keys_help), fontSize = 12.sp, color = Color.LightGray)
                wrong?.let { Text(stringResource(if (it == "wan_keys") R.string.lora_wrong_wan else R.string.lora_wrong_mesh), color = Bad, fontSize = 12.sp) }
                Section(stringResource(R.string.lora_sessions)) { sessions += listOf("", "", "") }
                sessions.forEachIndexed { i, r ->
                    KeyRow(r, listOf("DevAddr", "NwkSKey", "AppSKey", "FNwkSIntKey", "SNwkSIntKey", "NwkSEncKey"), packets.count { p -> p.wan?.text("devaddr").equals(r[0].removePrefix("0x"), true) && p.wan?.optString("mic_status") == "ok" },
                        { sessions[i] = it }) { sessions.removeAt(i) }
                    if (r.size == 3) TextButton({ sessions[i] = r + listOf("", "", "") }) { Text("+ LoRaWAN 1.1", fontSize = 11.sp) }
                }
                Section("AppKey (OTAA)") { apps += listOf("", "") }
                apps.forEachIndexed { i, r ->
                    KeyRow(r, listOf("AppKey", stringResource(R.string.name)), packets.count { p -> r[1].isNotEmpty() && p.wan?.text("mic_key_label") == r[1] }, { apps[i] = it }) { apps.removeAt(i) }
                }
                Section(stringResource(R.string.lora_mesh_channels)) { mesh += listOf("", "AQ==") }
                mesh.forEachIndexed { i, r ->
                    KeyRow(r, listOf(stringResource(R.string.name), "PSK"), packets.count { p -> p.mesh?.text("channel") == r[0] }, { mesh[i] = it }) { mesh.removeAt(i) }
                }
            }
        })
}

@Composable
private fun Section(title: String, add: () -> Unit) = Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
    Text(title, Modifier.weight(1f), fontWeight = FontWeight.Bold, color = Accent, fontSize = 13.sp)
    TextButton(add) { Text("+", fontSize = 20.sp) }
}

/** [uses]: packets that it has opened. */
@Composable
private fun KeyRow(values: List<String>, names: List<String>, uses: Int, set: (List<String>) -> Unit, remove: () -> Unit) = Column(Modifier.padding(bottom = 6.dp).background(Color(0x14FFFFFF), RoundedCornerShape(8.dp)).padding(6.dp)) {
    values.forEachIndexed { i, v ->
        OutlinedTextField(v, { t -> set(values.toMutableList().also { it[i] = t.replace("\n", "") }) }, Modifier.fillMaxWidth(), label = { Text(names[i], fontSize = 11.sp) }, singleLine = true,
            textStyle = TextStyle(fontSize = 12.sp, fontFamily = FontFamily.Monospace, color = Color.White))
    }
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(if (uses > 0) stringResource(R.string.lora_key_uses, uses) else "", Modifier.weight(1f), fontSize = 12.sp, color = Good)
        TextButton(remove) { Text(stringResource(R.string.lora_remove), fontSize = 12.sp) }
    }
}
