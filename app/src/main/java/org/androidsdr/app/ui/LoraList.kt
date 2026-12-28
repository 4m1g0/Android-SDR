package org.androidsdr.app.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.abs
import org.androidsdr.app.Lora
import org.androidsdr.app.LoraPacket
import org.androidsdr.app.LoraState
import org.androidsdr.app.R
import org.androidsdr.app.RadioState
import org.androidsdr.app.double
import org.androidsdr.app.objects

// ------------------------------------------------------------------ the channels: over the spectrum, and one box for each

/** [receiving]: what is arriving now, "SF9" or "FHSS". [fresh]: something ended there a moment ago. */
class LoraChannel(val freq: Double, val inside: Boolean, val receiving: String?, val fresh: Boolean, val packets: Int, val last: LoraPacket?)

private const val FRESH = 3000L
private fun near(a: Double, b: Double) = abs(a - b) < 1000

/** The channels of the plan, or the only one. Before the receiver runs they are there too, without anything. */
fun loraChannels(s: LoraState, radio: RadioState, packets: List<LoraPacket>, at: Long?): List<LoraChannel> {
    val status = s.status?.optJSONArray("channels")?.objects().orEmpty().takeIf { at == null }.orEmpty()
    val hopping = s.status?.optJSONObject("fhss")?.optJSONArray("active")?.objects().orEmpty().map { it.getDouble("freq_hz") }.takeIf { at == null }.orEmpty()
    val now = at ?: s.status?.double("t")?.let { (it * 1000).toLong() } ?: 0
    val freqs = Lora.plans.find { it.id.equals(s.plan, true) }?.channels ?: listOf(radio.vfo)
    return freqs.map { f ->
        val c = status.find { near(it.getDouble("freq_hz"), f) }
        val mine = packets.filter { near(it.freq, f) }
        val last = mine.firstOrNull()
        LoraChannel(f, c?.optBoolean("in_span") ?: true, c?.double("receiving_sf")?.let { "SF${it.toInt()}" } ?: "FHSS".takeIf { hopping.any { h -> near(h, f) } },
            last != null && now - last.time in -FRESH..FRESH, mine.size, last)
    }
}

/** The same channels for the spectrum, and where a frame of LR-FHSS is arriving. */
fun loraMarks(s: LoraState, channels: List<LoraChannel>, live: Boolean): List<SpectrumView.Mark> {
    val single = s.plan.isEmpty()
    val lr = s.status?.optJSONObject("fhss")?.optJSONArray("active")?.objects().orEmpty().takeIf { live }.orEmpty()
    return channels.map { c ->
        val sf = c.receiving?.takeIf { it != "FHSS" }
        SpectrumView.Mark(c.freq, s.width.toDouble(), (if (sf != null || c.fresh) Good else if (single) Warn else Accent).toArgb(), sf != null, sf, single)
    } + lr.map { SpectrumView.Mark(it.getDouble("freq_hz"), it.getDouble("bw_hz"), Good.toArgb(), label = "LR-FHSS", dashed = true) }
}

/** "868.1", or with the decimals it needs. */
private fun mhz(f: Double) = String.format(Locale.US, "%.4f", f / 1e6).trimEnd('0').let { if (it.endsWith('.')) it + "0" else it }

/** One box for each channel of a plan: what arrives in it, or the last thing that did, and how many packets. [shown]: the one of the live views. */
@Composable
fun ChannelBoxes(channels: List<LoraChannel>, shown: Int?, modifier: Modifier = Modifier, choose: (Int) -> Unit) = Row(modifier.fillMaxWidth().padding(4.dp), Arrangement.spacedBy(3.dp)) {
    channels.forEachIndexed { i, c ->
        val color = if (c.receiving != null || c.fresh) Good else if (c.packets > 0) Color.LightGray else Dim
        val shape = RoundedCornerShape(6.dp)
        Column(Modifier.weight(1f).testTag("channel").clip(shape).background(if (c.receiving != null) Good.copy(alpha = 0.25f) else if (c.fresh) Good.copy(alpha = 0.1f) else Plot)
            .border(1.dp, if (i == shown) Warn else if (c.receiving != null || c.fresh) Good.copy(alpha = 0.6f) else Edge, shape).clickable { choose(i) }.padding(vertical = 3.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(mhz(c.freq), fontSize = 11.sp, lineHeight = 13.sp, fontWeight = FontWeight.Bold, maxLines = 1, color = if (c.inside) Color.White else Dim)
            Text(if (!c.inside) "—" else c.receiving ?: c.last?.rate ?: "·", fontSize = 10.sp, lineHeight = 12.sp, maxLines = 1, color = color)
            Text("${c.packets}", fontSize = 10.sp, lineHeight = 12.sp, maxLines = 1, color = if (c.packets > 0) Accent else Dim)
        }
    }
}

// ------------------------------------------------------------------ the table of packets

private val LoRaBlue = Color(0xFF4CC2FF)
private const val TIME = 1.25f
private const val MHZ = 1.1f
private const val MODULATION = 1.6f
private const val NETWORK = 1.2f
private const val SNR = 0.8f
private const val CRC = 0.4f

/** The modulation, always with the same two colours: LoRa blue, LR-FHSS green. */
@Composable
fun ModulationTag(p: LoraPacket, modifier: Modifier = Modifier) {
    val color = if (p.hopping) Good else LoRaBlue
    Text(if (p.hopping) "LR-FHSS ${p.rate}" else p.rate, modifier.clip(RoundedCornerShape(4.dp)).background(color.copy(alpha = 0.16f)).padding(horizontal = 5.dp, vertical = 1.dp), fontSize = 11.sp, lineHeight = 14.sp, maxLines = 1,
        fontWeight = FontWeight.Bold, color = color)
}

fun networkName(p: LoraPacket) = when (p.network) { "lorawan" -> "LoRaWAN"; "meshtastic" -> "Meshtastic"; else -> "—" }

@Composable
private fun RowScope.Cell(text: String, weight: Float, color: Color = Color.LightGray, align: TextAlign = TextAlign.Start, bold: Boolean = false) =
    Text(text, Modifier.weight(weight), fontSize = 12.sp, lineHeight = 15.sp, maxLines = 1, overflow = TextOverflow.Ellipsis, color = color, textAlign = align, fontWeight = if (bold) FontWeight.Bold else null)

// Lying down the table is in the narrow column: the network goes to the second line.

/** What the columns of [PacketRow] are. */
@Composable
fun PacketHead() = Row(Modifier.fillMaxWidth().background(Edge.copy(alpha = 0.5f)).padding(10.dp, 4.dp), Arrangement.spacedBy(5.dp)) {
    Cell(stringResource(R.string.lora_time), TIME, Dim)
    Cell("MHz", MHZ, Dim)
    Cell(stringResource(R.string.lora_modulation), MODULATION, Dim)
    if (!wide()) Cell(stringResource(R.string.lora_network), NETWORK, Dim)
    Cell("SNR", SNR, Dim, TextAlign.End)
    Cell("✓", CRC, Dim, TextAlign.End)
}

/** A packet in two lines: how it came, in columns, and what it says. [fresh]: it has just arrived. */
@Composable
fun PacketRow(p: LoraPacket, fresh: Boolean = false, open: (Long) -> Unit) = Column(Modifier.testTag(if (p.hopping) "hopped" else "packet").fillMaxWidth().background(if (fresh) Good.copy(alpha = 0.1f) else Color.Transparent).clickable { open(p.id) }) {
    val narrow = wide()
    Row(Modifier.fillMaxWidth().padding(start = 10.dp, end = 10.dp, top = 5.dp), Arrangement.spacedBy(5.dp), Alignment.CenterVertically) {
        Cell(clockText(p.time), TIME)
        Cell(String.format(Locale.US, "%.3f", p.freq / 1e6) + if (p.inverted) "▼" else "", MHZ, Color.White)
        Box(Modifier.weight(MODULATION)) { ModulationTag(p) }
        if (!narrow) Cell(networkName(p), NETWORK)
        Cell("${fixed(p.snr, 0)} dB", SNR, align = TextAlign.End)
        Cell(crcMark(p), CRC, crcColor(p), TextAlign.End, true)
    }
    val what = if (narrow) p.summary else p.summary.removePrefix("LoRaWAN ").removePrefix("Meshtastic ")
    Text(buildAnnotatedString { p.text?.let { append("“$it”  ") }; append(what) }, Modifier.padding(start = 10.dp, end = 10.dp, top = 1.dp, bottom = 5.dp), fontSize = 13.sp, lineHeight = 17.sp, color = if (p.good) Color.White else Bad, maxLines = 1, overflow = TextOverflow.Ellipsis)
    Box(Modifier.fillMaxWidth().height(1.dp).background(Edge.copy(alpha = 0.6f)))
}

fun crcMark(p: LoraPacket) = if (!p.headerOk) "✗" else when (p.crcOk) { true -> "✓"; false -> "✗"; null -> "–" }
fun crcColor(p: LoraPacket) = if (!p.headerOk || p.crcOk == false) Bad else if (p.crcOk == true) Good else Dim

private val CLOCK = SimpleDateFormat("HH:mm:ss", Locale.US)            // of the UI thread only
fun clockText(time: Long): String = CLOCK.format(Date(time))
/** Whether it arrived in the last seconds, for who sees the list at the moment [now]. */
fun isFresh(p: LoraPacket, now: Long) = now - p.time in 0..FRESH
