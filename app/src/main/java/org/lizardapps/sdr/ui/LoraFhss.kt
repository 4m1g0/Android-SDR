package org.lizardapps.sdr.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.view.MotionEvent
import android.view.View
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.graphics.createBitmap
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import kotlinx.coroutines.delay
import org.lizardapps.sdr.FhssHop
import org.lizardapps.sdr.Lora
import org.lizardapps.sdr.LoraPacket
import org.lizardapps.sdr.LoraState
import org.lizardapps.sdr.R
import org.lizardapps.sdr.double
import org.lizardapps.sdr.objects
import org.lizardapps.sdr.text
import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale
import kotlin.math.PI
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

private fun hopColor(h: FhssHop) = if (h.outside || !h.ok) Bad else if (h.header) Color(0xFF4CC2FF) else if ((h.errors ?: 0) > 0) Color(0xFFFFB84D) else Good

// ------------------------------------------------------------------ what arrives now

/** Around the last frame of LR-FHSS, anywhere in the capture. */
@Composable
fun HopsLive(s: LoraState) {
    var view by remember { mutableStateOf<HopsView?>(null) }
    val owner = LocalLifecycleOwner.current
    AndroidView({ v -> HopsView(v).also { view = it } }, Modifier.fillMaxSize().clipToBounds())
    LaunchedEffect(view, owner, s.fhss) {
        val v = view ?: return@LaunchedEffect
        if (!s.fhss) return@LaunchedEffect
        owner.lifecycle.repeatOnLifecycle(Lifecycle.State.STARTED) {
            var since = v.since
            while (true) {
                val a = Lora.ask("fhss_lines", "since=$since")
                since = a.json.getLong("since")
                v.add(a)
                delay(100)
            }
        }
    }
    val active = s.status?.optJSONObject("fhss")?.optJSONArray("active")?.objects().orEmpty()
    if (active.isNotEmpty()) Box(Modifier.fillMaxSize().padding(bottom = 20.dp), Alignment.BottomCenter) {
        Text(active.joinToString("\n") { String.format(Locale.US, "● %.4f MHz  %d / %d", it.getDouble("freq_hz") / 1e6, it.getInt("done"), it.getInt("fragments")) },
            Modifier.background(Colors.surface.copy(alpha = 0.8f), RoundedCornerShape(8.dp)).padding(8.dp, 4.dp), fontSize = 12.sp, color = Good)
    }
    if (!s.fhss) Box(Modifier.fillMaxSize(), Alignment.Center) { Text(stringResource(R.string.fhss_off), Modifier.background(Colors.surface.copy(alpha = 0.8f)).padding(12.dp), fontSize = 13.sp) }
}

/** The power of the whole channel, 41 lines a second, the newest at the top: a frame is a series of short marks. */
private class HopsView(context: Context) : View(context) {
    private val density = resources.displayMetrics.density
    private var lines: Rows? = null
    private var low = 0.0
    private var high = 0.0
    private var ground = -1f
    private var seen = 0
    var since = 0L
        private set
    private val sharp = Paint()
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 11 * density; color = 0xFF94A1B5.toInt() }

    fun add(a: Lora.Answer) {
        val j = a.json
        since = j.getLong("since")
        val n = j.getInt("lines")
        val bins = j.getInt("bins")
        if (n == 0 || bins == 0) return
        if (lines?.bins != bins || low != j.getDouble("low_hz") || high != j.getDouble("high_hz")) { lines = Rows(bins, 500); ground = -1f; seen = 0 }
        low = j.getDouble("low_hz")
        high = j.getDouble("high_hz")
        for (k in 0 until n) {
            val sorted = IntArray(bins) { a.data[k * bins + it].toInt() and 255 }.apply { sort() }
            val level = sorted[bins / 4].toFloat()
            ground = if (ground < 0) level else ground + (level - ground) * if (level < ground) 0.2f else max(0.01f, 1f / ++seen)        // half dB
            lines!!.add { (((a.data[k * bins + it].toInt() and 255) - ground - 6) * 255 / 70).toInt() }
        }
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(0xFF05070A.toInt())
        val l = lines ?: return
        l.draw(canvas, 0f, 0f, width.toFloat(), height - 16 * density, sharp)
        for ((i, f) in listOf(low, (low + high) / 2, high).withIndex()) {
            text.textAlign = listOf(Paint.Align.LEFT, Paint.Align.CENTER, Paint.Align.RIGHT)[i]
            canvas.drawText(String.format(Locale.US, if (i == 1) "%.3f MHz" else "%.3f", f / 1e6), width * i / 2f + (1 - i) * 4 * density, height - 4 * density, text)
        }
    }
}

// ------------------------------------------------------------------ one frame

@Composable
fun HopPane(p: LoraPacket, hop: Int?, choose: (Int?) -> Unit) {
    var help by remember { mutableStateOf(false) }
    val answer by produceState<Lora.Answer?>(null) { value = Lora.ask("fhss_map", "id=${p.id}") }
    Box(Modifier.fillMaxSize()) {
        AndroidView({ c -> HopMapView(c) }, Modifier.fillMaxSize().clipToBounds()) {
            it.onSelect = { i -> if (i >= 0) choose(i) }
            it.show(p, answer?.takeIf { a -> a.error == null }, hop ?: -1)
        }
        if (answer?.error != null) Text(stringResource(R.string.fhss_map_gone), Modifier.align(Alignment.Center).padding(24.dp), color = Color.LightGray, fontSize = 13.sp)
        Row(Modifier.align(Alignment.BottomCenter)) { Overlay("?") { help = true } }       // beside the axis: no hop is under it
    }
    if (help) Help(R.string.fhss_help, R.string.fhss_help_text) { help = false }
}

@Composable
private fun Head(text: String) = Text(text, Modifier.padding(top = 10.dp, bottom = 2.dp), fontWeight = FontWeight.Bold, fontSize = 14.sp, color = Accent)

@Composable
private fun hopName(h: FhssHop) = if (h.header) stringResource(R.string.fhss_hop_header) else stringResource(R.string.fhss_hop_data, h.index + 1)

@Composable
private fun hopResult(h: FhssHop) = if (h.outside) stringResource(R.string.fhss_hop_outside) else if (h.header && !h.ok) stringResource(R.string.fhss_hop_lost)
    else h.errors?.let { stringResource(R.string.fhss_hop_errors, it, if (h.header) h.bits - 2 else h.bits) } ?: if (h.ok) "—" else stringResource(R.string.fhss_hop_lost)

/** The radio of a packet of LR-FHSS, and all its hops. */
@Composable
fun HopRadioPage(p: LoraPacket, selected: Int?, select: (Int) -> Unit) {
    val j = p.json
    Field(stringResource(R.string.lora_frequency), String.format(Locale.US, "%.4f MHz · %.1f kHz · %s %.1f kHz", p.freq / 1e6, j.getDouble("bw_hz") / 1000, stringResource(R.string.fhss_grid), j.getDouble("grid_hz") / 1000))
    Field(stringResource(R.string.lora_coding), listOfNotNull(j.getString("cr"), j.text("data_rate")).joinToString(" · "))
    Field(stringResource(R.string.fhss_sequence), if (j.getBoolean("hopping")) "${j.getInt("hop_id")}" else stringResource(R.string.fhss_no_hopping))
    Field(stringResource(R.string.fhss_headers), stringResource(R.string.fhss_headers_of, j.getInt("headers_ok"), j.getInt("headers")))
    Field(stringResource(R.string.fhss_fragments), "${p.hops.count { !it.header }}")
    Field(stringResource(R.string.fhss_snr), "${fixed(p.snr)} dB · RSSI ${fixed(j.getDouble("rssi_db"))} dBFS")
    Field(stringResource(R.string.fhss_offset), stringResource(R.string.fhss_offset_is, fixed(j.getDouble("offset_hz"), 0), j.getInt("device_offset"), fixed(j.getDouble("cfo_hz"), 0)))
    j.double("clock_ppm")?.let { Field(stringResource(R.string.fhss_clock), stringResource(R.string.fhss_clock_is, fixed(it, 0))) }
    Field(stringResource(R.string.lora_airtime), "${fixed(j.getDouble("airtime_ms"), 0)} ms")
    val good = p.crcOk == true
    Field("CRC", if (good) "OK" else String.format(Locale.US, "%04X ≠ %04X", j.getInt("crc_rx"), j.getInt("crc_calc")), if (good) Good else Bad)
    j.double("corrected")?.let { Field(stringResource(R.string.fhss_corrected), "${it.toInt()}") }
    j.text("recovery")?.let { Field(stringResource(R.string.fhss_recovery), it) }
    Head(stringResource(R.string.fhss_hops))
    p.hops.forEachIndexed { i, h ->
        Row(Modifier.fillMaxWidth().clickable { select(i) }.background(if (i == selected) Accent.copy(alpha = 0.25f) else Color.Transparent).padding(vertical = 4.dp), Arrangement.spacedBy(6.dp)) {
            Text(hopName(h), Modifier.weight(0.2f), fontSize = 12.sp, color = hopColor(h))
            Text("${fixed(h.t, 0)} ms", Modifier.weight(0.18f), fontSize = 12.sp)
            Text(String.format(Locale.US, "%.4f", h.freq / 1e6), Modifier.weight(0.2f), fontSize = 12.sp)
            Text(h.snr?.let { "${fixed(it, 0)} dB" } ?: "—", Modifier.weight(0.14f), fontSize = 12.sp)
            Text(hopResult(h), Modifier.weight(0.28f), fontSize = 12.sp, color = if (h.ok) Color.LightGray else Bad)
        }
    }
}

// ------------------------------------------------------------------ one hop, bit by bit

/** Frequency (Hz from the carrier, between samples) and phase (degrees), 4 values per bit. */
private class WaveCurve(val hz: FloatArray, val deg: FloatArray)

/** An element of the answer to "fhss_waves". The two bits of guard, that are always 0, go first. */
private class HopWave(j: JSONObject) {
    val rx = "00" + j.getString("bits")
    val tx = j.text("sent")?.let { "00$it" }
    val soft = j.getJSONArray("soft").let { a -> FloatArray(a.length()) { a.getDouble(it).toFloat() } }
    val got = WaveCurve(floats(j.getJSONArray("hz")), floats(j.getJSONArray("deg")))
    val ideal = ideal(tx ?: rx)
    /** The phase has no origin: what is between both curves. */
    val turned = (got.deg.average() - ideal.deg.average()).toFloat()
    val low = min(ideal.deg.min(), got.deg.min() - turned)
    val high = max(ideal.deg.max(), got.deg.max() - turned)
    fun wrong(i: Int) = tx != null && tx[i] != rx[i]

    private fun floats(a: JSONArray) = FloatArray(a.length()) { a.getInt(it).toFloat() }

    /** The same bits sent without noise and received through the same filter: half a period of a cosine, two bits long. */
    private fun ideal(bits: String): WaveCurve {
        val n = 4 * bits.length
        val phase = DoubleArray(n + 1)
        for (i in 0 until n) phase[i + 1] = phase[i] + if (bits[i / 4] == '1') PI / 8 else -PI / 8
        val arg = DoubleArray(n + 1) { i ->
            var re = 0.0
            var im = 0.0
            for (k in -4..4) phase[(i + k).coerceIn(0, n)].let { re += cos(PI * k / 8) * cos(it); im += cos(PI * k / 8) * sin(it) }
            atan2(im, re)
        }
        val deg = FloatArray(n + 1)
        val hz = FloatArray(n) { i ->
            val step = (arg[i + 1] - arg[i]).let { it - 2 * PI * Math.round(it / (2 * PI)) }
            deg[i + 1] = deg[i] + Math.toDegrees(step).toFloat()
            (step * 1953.125 / (2 * PI)).toFloat()
        }
        return WaveCurve(hz, deg)
    }
}

private val WAVE = Color(0xFF4CC2FF)
private val PHASE = Color(0xFFFFB84D)

@Composable
fun HopPage(p: LoraPacket, hop: Int, choose: (Int) -> Unit) {
    val answer by produceState<Lora.Answer?>(null, p.id) { value = Lora.ask("fhss_waves", "id=${p.id}") }
    val i = hop.coerceIn(p.hops.indices)
    val h = p.hops[i]
    Row(verticalAlignment = Alignment.CenterVertically) {
        TextButton({ choose(i - 1) }, enabled = i > 0) { Text("◀") }
        Column(Modifier.weight(1f), horizontalAlignment = Alignment.CenterHorizontally) {
            Text("${hopName(h)} · ${i + 1} / ${p.hops.size}", fontWeight = FontWeight.Bold, fontSize = 14.sp, color = hopColor(h))
            Text(listOfNotNull(String.format(Locale.US, "%.4f MHz", h.freq / 1e6), h.snr?.let { "${fixed(it, 0)} dB" }, hopResult(h).takeIf { it != "—" }).joinToString(" · "), fontSize = 12.sp, color = Color.LightGray)
        }
        TextButton({ choose(i + 1) }, enabled = i < p.hops.size - 1) { Text("▶") }
    }
    val a = answer ?: return
    val wave = remember(a, i) { a.json.optJSONArray("hops")?.optJSONObject(i)?.let(::HopWave) }
    if (wave == null) return Text(stringResource(if (a.error != null) R.string.fhss_waves_gone else if (h.outside) R.string.fhss_wave_outside else R.string.fhss_wave_lost), Modifier.padding(vertical = 16.dp), fontSize = 13.sp, color = Color.LightGray)
    HopBits(h, wave)
}

/** Its bits, and under them how the frequency goes up and down with each one, and the phase that adds up. A touch tells about a bit. */
@Composable
private fun HopBits(h: FhssHop, w: HopWave) {
    val m = rememberTextMeasurer(64)
    val n = w.rx.length
    var bit by remember(w) { mutableIntStateOf(-1) }
    val parts = if (h.header) listOf(Triple(0, 2, R.string.fhss_part_guard), Triple(2, 42, R.string.fhss_part_coded), Triple(42, 74, R.string.fhss_part_sync), Triple(74, 114, R.string.fhss_part_coded))
        else listOf(Triple(0, 2, R.string.fhss_part_guard), Triple(2, n, R.string.fhss_part_coded))
    val names = parts.map { stringResource(it.third) }
    val turns = stringResource(R.string.fhss_turns)
    val top = 42.dp                                 // of the frequency; the names of the parts and the bits are above
    val high = 110.dp
    val second = top + high + 14.dp                 // of the phase
    Row(Modifier.fillMaxWidth().padding(vertical = 4.dp).height(second + 100.dp).background(Plot, RoundedCornerShape(6.dp))) {
        Canvas(Modifier.width(38.dp).fillMaxHeight()) {
            val x = size.width - 4.dp.toPx()
            for ((v, text) in listOf(122 to "+122", 0 to "Hz", -122 to "−122")) label(m, text, x, top.toPx() + high.toPx() * (0.5f - v / 400f), 1f, 0.5f, WAVE, 10.sp)
            label(m, fixed(w.high / 360.0), x, second.toPx(), 1f, 0f, PHASE, 10.sp)
            label(m, turns, x, (second.toPx() + size.height) / 2, 1f, 0.5f, PHASE, 10.sp)
            label(m, fixed(w.low / 360.0), x, size.height - 2.dp.toPx(), 1f, 1f, PHASE, 10.sp)
        }
        BoxWithConstraints(Modifier.weight(1f)) {
            val wide = maxOf(maxWidth, 9.dp * n)    // a header has 114: they do not fit in a phone, so it slides
            Box(Modifier.fillMaxHeight().horizontalScroll(rememberScrollState())) {
                Canvas(Modifier.testTag("bits").width(wide).fillMaxHeight().pointerInput(w) { detectTapGestures { bit = (it.x / size.width * n).toInt().coerceIn(0, n - 1) } }) {
                    val cell = size.width / n
                    val from = top.toPx()
                    val tall = high.toPx()
                    val down = second.toPx()
                    parts.forEachIndexed { i, (a, b, _) ->
                        val color = listOf(Dim, WAVE, Color(0xFFB48CFF), WAVE)[i]
                        drawRect(color, Offset(a * cell + 1, 14.dp.toPx()), Size((b - a) * cell - 2, 2.dp.toPx()))
                        if (b - a > 2) label(m, names[i], (a + b) / 2f * cell, 0f, 0.5f, 0f, color, 10.sp)
                    }
                    for (i in 0 until n) {          // the brighter, the surer; a wrong one is red over all the picture
                        val bad = w.wrong(i)
                        val one = w.rx[i] == '1'
                        val sure = if (bad) 1f else if (i < 2) 0.4f else min(1f, 0.3f + w.soft[i - 2] / 12)
                        if (bad) drawRect(Bad.copy(alpha = 0.2f), Offset(i * cell, from), Size(cell, size.height - from))
                        drawRect((if (bad) Bad else if (one) Good else Color(0xFF2F5F8A)).copy(alpha = sure), Offset(i * cell + 0.5f, 18.dp.toPx()), Size(cell - 1, 18.dp.toPx()))
                        label(m, "${w.rx[i]}", (i + 0.5f) * cell, 27.dp.toPx(), 0.5f, 0.5f, if (bad || one) Color(0xFF04202E) else Color(0xFFCFE3F5), 11.sp)
                        drawLine(Color.White.copy(alpha = 0.08f), Offset(i * cell, from), Offset(i * cell, size.height))
                    }
                    if (bit >= 0) drawRect(Color.White, Offset(bit * cell, 17.dp.toPx()), Size(cell, size.height - 18.dp.toPx()), style = Stroke(1.dp.toPx()))
                    fun yf(v: Float) = from + tall * (0.5f - v.coerceIn(-200f, 200f) / 400)
                    fun yp(v: Float) = size.height - 4.dp.toPx() - (v - w.low) / max(90f, w.high - w.low) * (size.height - down - 6.dp.toPx())
                    for (v in listOf(122f, 0f, -122f)) drawLine(Color.White.copy(alpha = 0.2f), Offset(0f, yf(v)), Offset(size.width, yf(v)), pathEffect = PathEffect.dashPathEffect(floatArrayOf(8f, 8f)))
                    fun curve(v: FloatArray, shift: Float, color: Color, width: Float, y: (Float) -> Float) = drawPath(Path().apply {
                        for (i in v.indices) if (i == 0) moveTo(shift / 4 * cell, y(v[0])) else lineTo((i + shift) / 4 * cell, y(v[i]))
                    }, color, style = Stroke(width.dp.toPx()))
                    curve(w.got.hz, 0.5f, WAVE, 2f, ::yf)
                    curve(w.ideal.hz, 0.5f, Color.White.copy(alpha = 0.7f), 1f, ::yf)
                    curve(w.got.deg, 0f, PHASE, 2f) { yp(it - w.turned) }
                    curve(w.ideal.deg, 0f, Color.White.copy(alpha = 0.7f), 1f, ::yp)
                }
            }
        }
    }
    if (bit >= 0) Text(stringResource(R.string.fhss_bit, bit + 1, "${w.rx[bit]}", fixed(bit * 2.048)) + (if (bit < 2) " · " + stringResource(R.string.fhss_part_guard) else " · " + stringResource(R.string.fhss_sure, fixed(w.soft[bit - 2].toDouble()))) +
        if (w.wrong(bit)) " · " + stringResource(R.string.fhss_bit_wrong, "${w.tx!![bit]}") else "", fontSize = 13.sp, color = if (w.wrong(bit)) Bad else Color.White)
    Text(stringResource(R.string.fhss_bits_help), Modifier.padding(vertical = 4.dp), fontSize = 12.sp, color = Color.LightGray)
}

/** Power around a frame, time to the right and frequency upwards, with a box where the hop sequence says that each hop must be. */
@SuppressLint("ClickableViewAccessibility")
private class HopMapView(context: Context) : View(context) {
    private val density = resources.displayMetrics.density
    private var packet: LoraPacket? = null
    private var answer: Lora.Answer? = null
    private var picture: Bitmap? = null
    private var selected = -1
    private var t0 = 0.0
    private var t1 = 1.0
    private var f0 = 0.0
    private var f1 = 1.0
    var onSelect: (Int) -> Unit = {}
    private val smooth = Paint(Paint.FILTER_BITMAP_FLAG)
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 11 * density; color = 0xFF94A1B5.toInt() }
    private val src = Rect()
    private val dst = RectF()

    fun show(p: LoraPacket, a: Lora.Answer?, hop: Int) {
        packet = p
        selected = hop
        if (a !== answer) {
            answer = a
            picture = a?.let {
                val rows = it.json.getInt("rows")
                val cols = it.json.getInt("cols")
                val c = IntArray(rows * cols) { i -> CHIRP_COLORS[it.data[(rows - 1 - i / cols) * cols + i % cols].toInt() and 255] }
                createBitmap(cols, rows).apply { setPixels(c, 0, cols, 0, 0, cols, rows) }
            }
        }
        val j = answer?.json
        t0 = j?.getDouble("t0_ms") ?: 0.0
        t1 = j?.getDouble("t1_ms") ?: p.hops.maxOf { it.t + it.ms }
        f0 = j?.getDouble("f0_hz") ?: (p.freq - p.bw / 2.0 - 6000)
        f1 = j?.getDouble("f1_hz") ?: (p.freq + p.bw / 2.0 + 6000)
        invalidate()
    }

    private val floor get() = height - 36 * density
    private fun x(t: Double) = ((t - t0) / (t1 - t0) * width).toFloat()
    private fun y(f: Double) = ((f1 - f) / (f1 - f0) * floor).toFloat()

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(0xFF05070A.toInt())
        val p = packet ?: return
        picture?.let {
            src.set(0, 0, it.width, it.height)
            dst.set(0f, 0f, width.toFloat(), floor)
            canvas.drawBitmap(it, src, dst, smooth)
        }
        p.hops.forEachIndexed { i, h ->
            val c = hopColor(h)
            line.color = if (i == selected) 0xFFFFFFFF.toInt() else android.graphics.Color.argb(255, (c.red * 255).toInt(), (c.green * 255).toInt(), (c.blue * 255).toInt())
            line.strokeWidth = (if (i == selected) 2.5f else 1.2f) * density
            val half = max(4 * density, (y(h.freq - 488) - y(h.freq + 488)) / 2)
            canvas.drawRect(x(h.t), y(h.freq) - half, x(h.t + h.ms), y(h.freq) + half, line)
        }
        text.textAlign = Paint.Align.LEFT
        canvas.drawText(String.format(Locale.US, "%.3f – %.3f MHz", f0 / 1e6, f1 / 1e6), 4 * density, height - 14 * density, text)
        text.textAlign = Paint.Align.RIGHT
        canvas.drawText(String.format(Locale.US, "%.2f s", (t1 - t0) / 1000), width - 4 * density, height - 14 * density, text)
    }

    /** A tap chooses the nearest hop. */
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val p = packet ?: return false
        if (e.actionMasked == MotionEvent.ACTION_UP) {
            fun away(h: FhssHop): Float {
                val dx = max(0f, max(x(h.t) - e.x, e.x - x(h.t + h.ms)))
                val dy = y(h.freq) - e.y
                return dx * dx + dy * dy
            }
            val best = p.hops.indices.minBy { away(p.hops[it]) }
            onSelect(if (away(p.hops[best]) < 900 * density * density) best else -1)
        }
        return true
    }
}
