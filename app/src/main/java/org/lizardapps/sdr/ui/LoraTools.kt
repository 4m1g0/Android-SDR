package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.util.Locale
import kotlin.math.roundToInt
import org.lizardapps.sdr.Lora
import org.lizardapps.sdr.LoraPacket
import org.lizardapps.sdr.LoraState
import org.lizardapps.sdr.Phase
import org.lizardapps.sdr.R
import org.lizardapps.sdr.RadioState
import org.lizardapps.sdr.double
import org.lizardapps.sdr.objects
import org.json.JSONObject

@Composable
private fun Head(text: String) = Text(text, Modifier.padding(top = 12.dp, bottom = 4.dp), fontWeight = FontWeight.Bold, fontSize = 14.sp, color = Accent)

@Composable
private fun Bar(share: Double, color: Color, modifier: Modifier = Modifier) = Box(modifier.height(7.dp).background(Color(0xFF1B2740))) {
    Box(Modifier.fillMaxWidth(share.toFloat().coerceIn(0f, 1f)).fillMaxHeight().background(color))
}

/** Levels, channels and statistics of what is received, a calculator of the time on the air, and recording. */
@Composable
fun ColumnScope.ToolsPane(radio: RadioState, s: LoraState, packets: List<LoraPacket>) = Column(Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(12.dp, 4.dp)) {
    val st = s.status
    val now = System.currentTimeMillis()
    if (st != null) {
        Head(stringResource(R.string.lora_signal))
        if (st.optBoolean("out_of_span")) Text(stringResource(R.string.lora_out_of_span), fontSize = 12.sp, color = Bad)
        Field(stringResource(R.string.lora_level), "${fixed(st.optDouble("level_db"), 0)} / ${fixed(st.optDouble("noise_db"), 0)} dBFS")
        val best = st.double("sf")?.toInt()
        val scores = st.optJSONObject("sf_scores") ?: JSONObject()
        for (sf in 7..12) scores.double("$sf")?.let { v ->
            Row(Modifier.padding(vertical = 2.dp), verticalAlignment = Alignment.CenterVertically) {
                Text("SF$sf", Modifier.width(44.dp), fontSize = 12.sp, color = if (sf == best) Good else Color.White)
                Bar(v / 30, if (sf == best) Good else Accent, Modifier.weight(1f))
                Text("${fixed(v)} dB", Modifier.width(62.dp).padding(start = 8.dp), fontSize = 12.sp)
            }
        }
        if (best != null) Text(stringResource(R.string.lora_confidence, best, (st.optDouble("sf_confidence", 0.0) * 100).roundToInt()), fontSize = 12.sp, color = Color.LightGray)
        Channels(s, st, packets, now)
    }

    Head(stringResource(R.string.lora_statistics))
    st?.optJSONObject("counters")?.let { c ->
        Text(stringResource(R.string.lora_counters, c.optInt("packets"), c.optInt("crc_ok"), c.optInt("crc_bad"), c.optInt("no_crc"), c.optInt("no_header")), fontSize = 12.sp)
        Text("LoRaWAN ${c.optInt("lorawan")} · Meshtastic ${c.optInt("meshtastic")} · LR-FHSS ${c.optInt("lrfhss")}", fontSize = 12.sp)
    }
    val minute = packets.filter { now - it.time < 60_000 }
    Text(stringResource(R.string.lora_last_minute, minute.size, minute.sumOf { it.air } / 600), fontSize = 12.sp)
    if (packets.isNotEmpty()) {
        val mono = FontFamily.Monospace
        Text("         N   ✓ %   SNR      ms", Modifier.padding(top = 6.dp), fontSize = 12.sp, fontFamily = mono, color = Dim)
        val groups = remember(packets) { packets.groupBy { it.rate }.toSortedMap(compareBy({ it.length }, { it })) }
        for ((rate, l) in groups) {
            val checked = l.filter { it.crcOk != null || !it.headerOk }
            val right = if (checked.isEmpty()) "  –" else "%3d".format(100 * checked.count { it.crcOk == true } / checked.size)
            Text("%-6s%4d   %s  %5.1f  %6.0f".format(Locale.US, rate, l.size, right, l.map { it.snr }.average(), l.map { it.air }.average()), fontSize = 12.sp, fontFamily = mono)
        }
    }

    Head(stringResource(R.string.lora_calculator))
    Calculator(s)
    Record(radio, s)
}

/** Of a plan: a touch takes the live view to that channel; it goes on following what arrives, unless that is switched off. */
@Composable
private fun Channels(s: LoraState, st: JSONObject, packets: List<LoraPacket>, now: Long) {
    val list = st.optJSONArray("channels")?.objects().orEmpty()
    if (list.size < 2) return
    Head(stringResource(R.string.lora_channels))
    ChipRow(Modifier.offset(x = (-12).dp)) { SmallChip(stringResource(R.string.lora_follow), s.focus < 0) { Lora.set { it.copy(focus = if (it.focus < 0) maxOf(0, st.optInt("shown", 0)) else -1) } } }
    list.forEachIndexed { i, c ->
        val f = c.getDouble("freq_hz")
        val sf = c.double("receiving_sf")?.toInt()
        val hopping = st.optJSONObject("fhss")?.optJSONArray("active")?.objects().orEmpty().any { it.getDouble("freq_hz") == f }
        val busy = remember(packets) { packets.filter { it.freq == f && now - it.time < 300_000 }.sumOf { it.air } / 3000 }
        Column(Modifier.fillMaxWidth().padding(vertical = 2.dp).background(if (s.focus == i || s.focus < 0 && st.optInt("shown", -1) == i) Accent.copy(alpha = 0.15f) else Colors.surface, RoundedCornerShape(8.dp))
            .clickable { if (s.focus < 0) Lora.look(i) else Lora.set { it.copy(focus = i) } }.padding(8.dp, 5.dp)) {
            Row {
                Text("$i  " + String.format(Locale.US, "%.4f", f / 1e6), Modifier.weight(1f), fontSize = 13.sp, color = if (c.optBoolean("in_span")) Color.White else Color.Gray)
                Text(sf?.let { "● SF$it" } ?: "● LR-FHSS".takeIf { hopping } ?: c.optJSONObject("last")?.let { "SF${it.optInt("sf")} ${fixed(it.optDouble("snr_db"), 0)} dB" }.orEmpty(), fontSize = 12.sp, color = if (sf != null || hopping) Good else Color.LightGray)
            }
            Bar((c.optDouble("level_db", -130.0) - c.optDouble("noise_db", -130.0)) / 40, if (sf != null) Good else Accent, Modifier.fillMaxWidth())
            Text(stringResource(R.string.lora_channel_stats, c.optInt("packets"), busy, c.optDouble("noise_db", -130.0)), fontSize = 11.sp, color = Color.LightGray)
        }
    }
}

@Composable
private fun Calculator(s: LoraState) {
    var sf by rememberSaveable { mutableIntStateOf(if (s.sf > 0) s.sf else 7) }
    var bw by rememberSaveable { mutableIntStateOf(s.width) }
    var cr by rememberSaveable { mutableIntStateOf(1) }
    var length by rememberSaveable { mutableIntStateOf(20) }
    var preamble by rememberSaveable { mutableIntStateOf(8) }
    ChipRow(Modifier.offset(x = (-12).dp), title = stringResource(R.string.lora_spreading)) { for (v in 7..12) SmallChip("SF$v", sf == v) { sf = v } }
    ChipRow(Modifier.offset(x = (-12).dp), title = stringResource(R.string.bandwidth)) { for (v in Lora.BANDWIDTHS) SmallChip("${v / 1000} kHz", bw == v) { bw = v } }
    ChipRow(Modifier.offset(x = (-12).dp), title = stringResource(R.string.lora_coding)) { for (v in 1..4) SmallChip("4/${4 + v}", cr == v) { cr = v } }
    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        NumberField(stringResource(R.string.lora_length), length, { length = it.coerceAtMost(255) }, Modifier.weight(1f))
        NumberField(stringResource(R.string.lora_preamble), preamble, { preamble = it }, Modifier.weight(1f))
    }
    val ms = Lora.airtime(sf, bw, length, cr, preamble, crc = true, explicit = true)
    val rate = sf * cr.let { 4.0 / (4 + it) } * bw / (1 shl sf)
    Text(stringResource(R.string.lora_calculated, ms, (1 shl sf) * 1000.0 / bw, rate, ms / 10), Modifier.padding(top = 4.dp), fontSize = 13.sp)
}

/** Records the band, to share it or to find out the bandwidth of what there is. */
@Composable
private fun Record(radio: RadioState, s: LoraState) {
    val context = LocalContext.current
    var seconds by rememberSaveable { mutableIntStateOf(5) }
    var probing by rememberSaveable { mutableStateOf(false) }
    var busy by rememberSaveable { mutableStateOf(false) }
    var probe by remember { mutableStateOf<Lora.Answer?>(null) }
    val running = radio.phase == Phase.RUNNING
    val done = s.recorded
    LaunchedEffect(done, running) {
        if (!running) busy = false
        if (done == null || !busy) return@LaunchedEffect
        if (probing) probe = Lora.ask("probe", "path=${done.getString("path")};rate=${done.getLong("rate")};center=${done.getLong("center_hz")};freq=${done.getLong("freq_hz")}")
        busy = false
    }
    Head(stringResource(R.string.lora_probe))
    Text(stringResource(R.string.lora_probe_help), fontSize = 12.sp, color = Color.LightGray)
    Button({ probe = null; probing = true; busy = true; Lora.record(1.5) }, enabled = running && !busy && s.plan.isEmpty()) { Text(stringResource(R.string.lora_probe_start), fontSize = 12.sp) }
    probe?.let { a ->
        if (a.error != null) return@let Text(stringResource(loraError(a.error)), color = Bad, fontSize = 12.sp)
        for (r in a.json.getJSONArray("results").objects()) {
            val sf = r.getInt("sf")
            Text("${r.getInt("bw") / 1000} kHz: " + if (sf == 0) "—" else "SF$sf · ${fixed(r.getDouble("score"))} dB · ${(r.getDouble("confidence") * 100).roundToInt()} %",
                Modifier.clickable { Lora.set { it.copy(bw = r.getInt("bw")) } }.padding(vertical = 3.dp), fontSize = 13.sp, color = if (sf == 0) Color.Gray else Color.White)
        }
    }
    Head(stringResource(R.string.lora_record))
    Row(verticalAlignment = Alignment.CenterVertically) {
        Slider(seconds.toFloat(), { seconds = it.roundToInt() }, Modifier.weight(1f), valueRange = 1f..20f)
        Text("$seconds s", Modifier.width(48.dp).padding(start = 8.dp), fontSize = 13.sp)
    }
    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Button({ probing = false; busy = true; Lora.record(seconds.toDouble()) }, enabled = running && !busy) { Text(stringResource(if (busy && !probing) R.string.lora_recording else R.string.lora_record_start), fontSize = 12.sp) }
        if (done != null && done.optBoolean("ok") && !busy) TextButton({ Lora.shareRecording(context, done) }) {
            Text(stringResource(R.string.lora_share) + String.format(Locale.US, " (%.0f MB)", done.getLong("samples") * 2 / 1e6), fontSize = 12.sp)
        }
    }
    if (done != null && !done.optBoolean("ok")) Text(stringResource(R.string.lora_err_file), color = Bad, fontSize = 12.sp)
}
