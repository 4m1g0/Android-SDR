package org.androidsdr.app.ui

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.graphics.drawscope.CanvasDrawScope
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.drawscope.translate
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.TextMeasurer
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.conflate
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.androidsdr.app.Flight
import org.androidsdr.app.FlightFile
import org.androidsdr.app.R
import org.androidsdr.app.Sample
import org.androidsdr.app.Share
import org.androidsdr.app.SondeLog
import java.text.DateFormat
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.abs

/*
 * The flights of the sondes: the list of them, the page of one with its graphs, and taking its data out of the phone.
 */

/** The longest silence that a line goes over, s. */
private const val GAP = 60.0

private enum class Quantity(val title: Int, val unit: String, val decimals: Int, val missing: Int, val of: (Sample) -> Double?) {
    ALTITUDE(R.string.det_altitude, "m", 0, R.string.no_altitude, { it.alt }),
    TEMPERATURE(R.string.det_temperature, "°C", 1, R.string.no_temperature, { it.temp }),
    HUMIDITY(R.string.det_humidity, "%", 0, R.string.no_humidity, { it.humidity }),
    PRESSURE(R.string.det_pressure, "hPa", 1, R.string.no_pressure, { it.pressure }),
    CLIMB(R.string.det_climb, "m/s", 1, R.string.no_climb, { it.climb }),
    SPEED(R.string.det_speed, "m/s", 1, R.string.no_speed, { it.speed }),
}

/** Points of a line that is not broken. [along]: time or altitude. */
private class Stretch(val along: DoubleArray, val value: DoubleArray, val falling: Boolean)
private class Graph(val quantity: Quantity, val stretches: List<Stretch>, val low: Double, val high: Double)
/** A flight ready to be drawn. [vertical]: against altitude, which goes up the graph; otherwise against time. [burst]: its reading, if it was seen. */
private class Plotted(val samples: List<Sample>, val vertical: Boolean, val graphs: List<Graph>, val from: Double, val to: Double, val burst: Sample?)

/** The reading at the highest point, if the sonde was later seen well below it. */
private fun burstOf(samples: List<Sample>): Sample? {
    val top = samples.indices.filter { samples[it].alt != null }.maxByOrNull { samples[it].alt!! } ?: return null
    return samples[top].takeIf { b -> (top + 1 until samples.size).any { (samples[it].alt ?: b.alt!!) < b.alt!! - 300 } }
}

/** For each pixel of the independent axis only the first, lowest, highest and last reading: the line looks the same with thousands of them. */
private fun thin(along: List<Double>, value: List<Double>, from: Double, to: Double, pixels: Int): List<Int> {
    val out = ArrayList<Int>()
    val scale = pixels / (to - from)
    var i = 0
    while (i < along.size) {
        val pixel = ((along[i] - from) * scale).toInt()
        var j = i
        var low = i
        var high = i
        while (j + 1 < along.size && ((along[j + 1] - from) * scale).toInt() == pixel) {
            j++
            if (value[j] < value[low]) low = j
            if (value[j] > value[high]) high = j
        }
        var last = -1
        for (k in intArrayOf(i, minOf(low, high), maxOf(low, high), j)) if (k != last) { out.add(k); last = k }
        i = j + 1
    }
    return out
}

private fun plot(samples: List<Sample>, vertical: Boolean, pixels: Int): Plotted {
    val burst = burstOf(samples)
    val along = { s: Sample -> if (vertical) s.alt else s.t }
    val all = samples.mapNotNull(along)
    val from = all.minOrNull() ?: 0.0
    val to = maxOf(all.maxOrNull() ?: 1.0, from + 1)
    val graphs = Quantity.entries.filter { !vertical || it != Quantity.ALTITUDE }.mapNotNull { q ->
        val stretches = ArrayList<Stretch>()
        var x = ArrayList<Double>()
        var y = ArrayList<Double>()
        var falling = false
        var last = 0.0
        fun close() {
            if (x.isEmpty()) return
            val keep = thin(x, y, from, to, pixels)
            stretches.add(Stretch(DoubleArray(keep.size) { x[keep[it]] }, DoubleArray(keep.size) { y[keep[it]] }, falling))
            x = ArrayList()
            y = ArrayList()
        }
        var low = Double.MAX_VALUE
        var high = -Double.MAX_VALUE
        for (s in samples) {
            val v = q.of(s) ?: continue
            val a = along(s) ?: continue
            val down = vertical && burst != null && s.t > burst.t
            if (x.isNotEmpty() && (s.t - last > GAP || down != falling)) close()
            falling = down
            last = s.t
            x.add(a)
            y.add(v)
            low = minOf(low, v)
            high = maxOf(high, v)
        }
        close()
        if (stretches.isEmpty()) return@mapNotNull null
        val room = if (high > low) (high - low) * 0.06 else 1.0
        Graph(q, stretches, low - room, high + room)
    }
    return Plotted(samples, vertical, graphs, from, to, burst)
}

private fun clock(t: Double, pattern: String = "HH:mm") = SimpleDateFormat(pattern, Locale.US).format(Date((t * 1000).toLong()))

/** The part of a graph inside its labels, px. */
private class Area(val left: Float, val top: Float, val right: Float, val bottom: Float) {
    constructor(width: Float, height: Float, d: Density, title: Float = 0f) : this(46 * d.density, (title + 8) * d.density, width - 12 * d.density, height - 20 * d.density)
}

/** Where a reading is in a graph. */
private fun place(p: Plotted, g: Graph, a: Area, along: Double, value: Double): Offset {
    val u = ((along - p.from) / (p.to - p.from)).toFloat()
    val v = ((value - g.low) / (g.high - g.low)).toFloat()
    return if (p.vertical) Offset(a.left + v * (a.right - a.left), a.bottom - u * (a.bottom - a.top)) else Offset(a.left + u * (a.right - a.left), a.bottom - v * (a.bottom - a.top))
}

private fun DrawScope.graph(m: TextMeasurer, p: Plotted, g: Graph, a: Area, burstName: String, cursor: Sample?) {
    fun x(v: Float) = drawLine(Grid, Offset(v, a.top), Offset(v, a.bottom))
    fun y(v: Float) = drawLine(Grid, Offset(a.left, v), Offset(a.right, v))
    fun number(v: Double) = fixed(v, if (abs(v - Math.round(v)) < 1e-6) 0 else 1)
    val values = ticks(g.low, g.high, 4)
    for (v in values) place(p, g, a, p.from, v).let {
        if (p.vertical) { x(it.x); label(m, number(v), it.x, a.bottom + 3.dp.toPx(), 0.5f, 0f) } else { y(it.y); label(m, number(v), a.left - 5.dp.toPx(), it.y, 1f, 0.5f) }
    }
    if (p.vertical) for (v in ticks(p.from, p.to, 5)) place(p, g, a, v, g.low).let { y(it.y); label(m, number(v), a.left - 5.dp.toPx(), it.y, 1f, 0.5f) }
    else {
        val step = intArrayOf(10, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 14400, 43200, 86400).firstOrNull { (p.to - p.from) / it <= 5 } ?: 86400
        var t = Math.ceil(p.from / step) * step
        while (t <= p.to) {
            val at = place(p, g, a, t, g.low)
            x(at.x)
            label(m, clock(t, if (step < 60) "HH:mm:ss" else "HH:mm"), at.x, a.bottom + 3.dp.toPx(), if (at.x > a.right - 20.dp.toPx()) 0.9f else 0.5f, 0f)
            t += step
        }
    }
    clipRect(a.left - 3, a.top - 3, a.right + 3, a.bottom + 3) {
        for (s in g.stretches) {
            val color = Hues[if (s.falling) 1 else 0]
            if (s.along.size == 1) drawCircle(color, 2.dp.toPx(), place(p, g, a, s.along[0], s.value[0]))
            else drawPath(Path().apply {
                for (i in s.along.indices) place(p, g, a, s.along[i], s.value[i]).let { if (i == 0) moveTo(it.x, it.y) else lineTo(it.x, it.y) }
            }, color, style = Stroke(1.8.dp.toPx(), join = StrokeJoin.Round))
        }
    }
    p.burst?.let { b ->
        val at = place(p, g, a, if (p.vertical) b.alt!! else b.t, g.low)
        val line = Color.White.copy(alpha = 0.55f)
        if (p.vertical) {
            drawLine(line, Offset(a.left, at.y), Offset(a.right, at.y), 1.dp.toPx())
            label(m, burstName, a.right - 2.dp.toPx(), at.y + 2.dp.toPx(), 1f, 0f, Color.White)
        } else {
            drawLine(line, Offset(at.x, a.top), Offset(at.x, a.bottom), 1.dp.toPx())
            label(m, burstName, at.x + 3.dp.toPx(), a.top, if (at.x > a.right - 60.dp.toPx()) 1.1f else 0f, 0f, Color.White)
        }
    }
    val c = cursor ?: return
    val along = (if (p.vertical) c.alt else c.t) ?: return
    val at = place(p, g, a, along, g.low)
    if (p.vertical) drawLine(Color.White, Offset(a.left, at.y), Offset(a.right, at.y), 1.dp.toPx()) else drawLine(Color.White, Offset(at.x, a.top), Offset(at.x, a.bottom), 1.dp.toPx())
    g.quantity.of(c)?.let { drawCircle(Plot, 5.dp.toPx(), place(p, g, a, along, it)); drawCircle(Color.White, 3.5.dp.toPx(), place(p, g, a, along, it)) }
}

/** The reading under the finger: the nearest in time, or, against altitude, the one whose point is nearest (the way up and the way down cross the same heights). */
private fun under(p: Plotted, g: Graph, a: Area, finger: Offset): Sample? {
    if (!p.vertical) {
        val t = p.from + (finger.x - a.left) / (a.right - a.left) * (p.to - p.from)
        return p.samples.minByOrNull { abs(it.t - t) }
    }
    return p.samples.filter { it.alt != null && g.quantity.of(it) != null }.minByOrNull {
        val at = place(p, g, a, it.alt!!, g.quantity.of(it)!!)
        val dx = (at.x - finger.x) / 4
        val dy = at.y - finger.y
        dx * dx + dy * dy
    }
}

@Composable
private fun GraphView(m: TextMeasurer, p: Plotted, g: Graph, cursor: Sample?, height: Int, pick: (Sample) -> Unit) {
    val burst = stringResource(R.string.det_burst_mark)
    val name = stringResource(g.quantity.title) + " (" + g.quantity.unit + ")"
    Column {
        Text(if (p.vertical) stringResource(R.string.against_altitude_title, name) else name, Modifier.padding(bottom = 2.dp), fontSize = 13.sp, fontWeight = FontWeight.Medium)
        val now by rememberUpdatedState(p to g)
        fun Modifier.finger() = pointerInput(Unit) { detectTapGestures { at -> under(now.first, now.second, Area(size.width.toFloat(), size.height.toFloat(), this), at)?.let(pick) } }
            .pointerInput(Unit) {
                detectHorizontalDragGestures { change, _ ->
                    change.consume()
                    under(now.first, now.second, Area(size.width.toFloat(), size.height.toFloat(), this), change.position)?.let(pick)
                }
            }
        Canvas(Modifier.fillMaxWidth().height(height.dp).background(Plot, RoundedCornerShape(6.dp)).testTag("graph_" + g.quantity.name).finger()) {
            graph(m, p, g, Area(size.width, size.height, this), burst, cursor)
        }
    }
}

/** All the graphs, one under the other, as a picture. */
private fun picture(m: TextMeasurer, d: Density, p: Plotted, titles: List<String>, heading: String, burst: String): Bitmap {
    val width = (420 * d.density).toInt()
    val each = (210 * d.density).toInt()
    val top = (30 * d.density).toInt()
    val image = ImageBitmap(width, top + each * p.graphs.size)
    val size = Size(width.toFloat(), image.height.toFloat())
    CanvasDrawScope().draw(d, LayoutDirection.Ltr, androidx.compose.ui.graphics.Canvas(image), size) {
        drawRect(Plot)
        label(m, heading, 8.dp.toPx(), 6.dp.toPx(), 0f, 0f, Color.White, 14.sp)
        p.graphs.forEachIndexed { i, g ->
            translate(top = (top + i * each).toFloat()) {
                label(m, titles[i], 8.dp.toPx(), 4.dp.toPx(), 0f, 0f, Color.White, 12.sp)
                graph(m, p, g, Area(width.toFloat(), each.toFloat(), d, 18f), burst, null)
            }
        }
    }
    return image.asAndroidBitmap()
}

private fun source(f: Flight) = if (f.demo) R.string.flight_demo else if (f.mine) R.string.flight_mine else R.string.flight_hub

private fun duration(seconds: Double) = (seconds / 60).toInt().let { if (it >= 60) "${it / 60} h ${it % 60} min" else "$it min" }

@Composable
private fun Page(close: () -> Unit, content: @Composable ColumnScope.() -> Unit) = Dialog(close, DialogProperties(usePlatformDefaultWidth = false)) {
    Surface(Modifier.fillMaxSize(), color = Colors.background) { Column(content = content) }
}

/** Title of a page, with its way out. */
@Composable
private fun Heading(title: String, close: () -> Unit, more: @Composable () -> Unit = {}) = Row(Modifier.fillMaxWidth().padding(12.dp, 4.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
    Text(title, Modifier.weight(1f), fontSize = 17.sp, fontWeight = FontWeight.Bold, maxLines = 2)
    more()
    TextButton(close) { Text(stringResource(R.string.close)) }
}

/** Every flight in the log, newest first. */
@Composable
fun FlightList(close: () -> Unit, open: (String) -> Unit) = Page(close) {
    val flights by SondeLog.flights.collectAsStateWithLifecycle()
    var doomed by remember { mutableStateOf<Flight?>(null) }
    Heading(stringResource(R.string.flights), close)
    if (flights.isEmpty()) Text(stringResource(R.string.no_flights), Modifier.padding(16.dp), color = Dim)
    LazyColumn(Modifier.weight(1f)) {
        items(flights, key = { it.serial }) { f ->
            Row(Modifier.fillMaxWidth().clickable { open(f.serial) }.padding(12.dp, 8.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("${f.serial}  ·  ${f.type}", fontWeight = FontWeight.Medium)
                    Text(DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT).format(Date((f.first * 1000).toLong())) + "  ·  " + stringResource(source(f)), fontSize = 12.sp, color = Dim)
                    Text(listOfNotNull(f.maxAlt?.let { stringResource(R.string.flight_highest, fixed(it, 0)) }, stringResource(R.string.flight_lasted, duration(f.last - f.first))).joinToString("  ·  "),
                        fontSize = 12.sp, color = Dim)
                }
                TextButton({ doomed = f }) { Text(stringResource(R.string.delete_flight)) }
            }
            HorizontalDivider(color = Grid)
        }
    }
    doomed?.let { f ->
        AlertDialog({ doomed = null }, confirmButton = { TextButton({ SondeLog.delete(f.serial); doomed = null }) { Text(stringResource(R.string.delete_flight)) } },
            dismissButton = { TextButton({ doomed = null }) { Text(stringResource(R.string.cancel)) } }, text = { Text(stringResource(R.string.delete_flight_ask, f.serial)) })
    }
}

/** The readings of a flight, read again as it grows. Null while they are being read for the first time. */
@Composable
private fun samplesOf(serial: String): List<Sample>? {
    var samples by remember(serial) { mutableStateOf<List<Sample>?>(null) }
    LaunchedEffect(serial) {
        SondeLog.flights.map { all -> all.find { it.serial == serial }?.let { it.samples to it.last } }.distinctUntilChanged().conflate().collect {
            samples = withContext(Dispatchers.IO) { SondeLog.samples(serial) }
            delay(2000)         // a sonde says something each second: no need to draw each time
        }
    }
    return samples
}

/** The graphs of a flight, against time or altitude, and what they say where the finger is. */
@Composable
fun FlightPage(serial: String, close: () -> Unit) = Page(close) {
    val flight = SondeLog.flights.collectAsStateWithLifecycle().value.find { it.serial == serial }
    val samples = samplesOf(serial)
    var vertical by rememberSaveable { mutableStateOf(false) }
    var time by rememberSaveable { mutableStateOf<Double?>(null) }          // of the reading under the finger
    var download by rememberSaveable { mutableStateOf(false) }
    val pixels = LocalWindowInfo.current.containerSize.width.coerceAtLeast(300)
    val plotted by produceState<Plotted?>(null, samples, vertical, pixels) { value = samples?.let { withContext(Dispatchers.Default) { plot(it, vertical, pixels) } } }
    val wide = wide()
    val m = rememberTextMeasurer(64)
    Heading(serial + (flight?.let { "  ·  " + it.type } ?: ""), close) {
        OutlinedButton({ download = true }, enabled = !samples.isNullOrEmpty()) { Text(stringResource(R.string.download)) }
    }
    val p = plotted
    if (p == null || p.samples.isEmpty()) {
        Text(stringResource(if (p == null) R.string.reading else R.string.no_readings), Modifier.padding(16.dp), color = Dim)
    } else {
        val cursor = time?.let { t -> p.samples.minByOrNull { abs(it.t - t) } }
        val graphs: @Composable (Modifier) -> Unit = { modifier ->
            Column(modifier.verticalScroll(rememberScrollState()).padding(12.dp, 4.dp).testTag("graphs"), Arrangement.spacedBy(12.dp)) {
                Headline(flight, p)
                ChipRow(title = stringResource(R.string.horizontal_axis)) {
                    SmallChip(stringResource(R.string.against_time), !vertical) { vertical = false }
                    SmallChip(stringResource(R.string.against_altitude), vertical) { vertical = true }
                }
                if (p.vertical && p.burst != null) Legend(listOf(Curve(stringResource(R.string.det_ascent), Hues[0], emptyList()), Curve(stringResource(R.string.det_descent), Hues[1], emptyList())))
                for (g in p.graphs) GraphView(m, p, g, cursor, if (p.vertical) if (wide) 280 else 340 else 180) { time = it.t }
                for (q in Quantity.entries) if (p.samples.none { q.of(it) != null }) Text(stringResource(q.missing), fontSize = 12.sp, color = Dim)
                Text(stringResource(R.string.gaps_note), fontSize = 12.sp, color = Dim)
            }
        }
        if (wide) Row(Modifier.weight(1f)) {
            graphs(Modifier.weight(1f).fillMaxHeight())
            Column(Modifier.width(200.dp).fillMaxHeight().background(Colors.surface).verticalScroll(rememberScrollState())) { Readout(cursor, p) }
        } else {
            graphs(Modifier.weight(1f).fillMaxWidth())
            Column(Modifier.fillMaxWidth().background(Colors.surface)) { Readout(cursor, p) }
        }
    }
    if (download) DownloadDialog(serial) { download = false }
}

/** The flight in a few numbers. */
@Composable
private fun Headline(flight: Flight?, p: Plotted) {
    val r = LocalResources.current
    val values = ArrayList<Value>()
    fun add(label: Int, value: String, unit: String = "", help: Int = 0) = values.add(Value(r.getString(label), value, unit, if (help == 0) null else r.getString(help)))
    val first = p.samples.first()
    val last = p.samples.last()
    add(R.string.flight_start, DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT).format(Date((first.t * 1000).toLong())))
    add(R.string.flight_duration, duration(last.t - first.t))
    val top = p.samples.mapNotNull { it.alt }.maxOrNull()
    top?.let { add(R.string.det_max_alt, fixed(it, 0), "m", R.string.det_altitude_help) }
    p.burst?.let { add(R.string.det_burst, fixed(it.alt!!, 0), "m", R.string.det_burst_help) }
    // Mean speeds, from the first reading to the highest one and from that one to the last.
    val peak = p.samples.firstOrNull { it.alt == top && top != null }
    fun rate(a: Sample, b: Sample) = if (b.t - a.t > 60 && a.alt != null && b.alt != null) (b.alt - a.alt) / (b.t - a.t) else null
    peak?.let { rate(p.samples.first { s -> s.alt != null }, it) }?.takeIf { it > 0.5 }?.let { add(R.string.flight_ascent_rate, fixed(it), "m/s", R.string.flight_rate_help) }
    p.burst?.let { b -> rate(b, p.samples.last { it.alt != null }) }?.let { add(R.string.flight_descent_rate, fixed(-it), "m/s", R.string.flight_rate_help) }
    add(R.string.flight_readings, p.samples.size.toString())
    flight?.let { add(R.string.flight_source, r.getString(source(it))) }
    Values(values)
}

/** What the graphs say at the chosen instant. */
@Composable
private fun Readout(cursor: Sample?, p: Plotted) = Column(Modifier.padding(12.dp, 6.dp).testTag("readout")) {
    if (cursor == null) {
        Text(stringResource(R.string.touch_graph), fontSize = 12.sp, color = Dim)
        return@Column
    }
    Text(stringResource(R.string.at_instant, clock(cursor.t, "HH:mm:ss")), fontSize = 12.sp, color = Dim)
    FlowRow(Modifier.fillMaxWidth(), Arrangement.spacedBy(16.dp), Arrangement.spacedBy(2.dp)) {
        for (q in Quantity.entries) if (p.samples.any { q.of(it) != null }) Column {
            Text(stringResource(q.title), fontSize = 11.sp, color = Dim)
            Text(q.of(cursor)?.let { fixed(it, q.decimals) + " " + q.unit } ?: "—", fontSize = 15.sp, fontWeight = FontWeight.Medium)
        }
    }
}

/** A format and where to put it. */
@Composable
fun DownloadDialog(serial: String, close: () -> Unit) {
    val context = LocalContext.current
    val r = LocalResources.current
    val scope = rememberCoroutineScope()
    val m = rememberTextMeasurer(64)
    val density = LocalDensity.current
    var format by rememberSaveable { mutableStateOf(0) }           // of [FlightFile]; one more: the picture of the graphs
    var result by remember { mutableStateOf<String?>(null) }
    var busy by remember { mutableStateOf(false) }
    val files = listOf(R.string.file_csv to R.string.file_csv_help, R.string.file_gpx to R.string.file_gpx_help, R.string.file_kml to R.string.file_kml_help, R.string.file_png to R.string.file_png_help)

    fun save(share: Boolean) {
        busy = true
        result = null
        scope.launch {
            val file = FlightFile.entries.getOrNull(format)
            val samples = withContext(Dispatchers.IO) { SondeLog.samples(serial) }
            val name = "sonde_${serial.filter { it.isLetterOrDigit() || it == '-' }}" + (samples.firstOrNull()?.let { "_" + clock(it.t, "yyyyMMdd-HHmm") } ?: "") + "." + (file?.extension ?: "png")
            val image = if (file != null) null else runCatching {
                withContext(Dispatchers.Default) {
                    val p = plot(samples, false, 1200)
                    picture(m, density, p, p.graphs.map { r.getString(it.quantity.title) + " (" + it.quantity.unit + ")" }, serial, r.getString(R.string.det_burst_mark))
                }
            }.getOrNull()
            val type = file?.mime ?: "image/png"
            val write = { to: java.io.File ->
                if (file != null) SondeLog.write(serial, file, to) else to.outputStream().use { check(image!!.compress(Bitmap.CompressFormat.PNG, 100, it)) }
            }
            val ok = if (file == null && image == null) false else if (share) Share.send(context, name, type, write) else Share.download(context, name, type, write)
            busy = false
            result = if (!ok) r.getString(R.string.file_failed) else if (share) r.getString(R.string.file_shared, name) else r.getString(R.string.file_saved, "Download/AndroidSDR/$name")
        }
    }

    AlertDialog(close, confirmButton = { TextButton(close) { Text(stringResource(R.string.close)) } }, title = { Text(stringResource(R.string.download_title, serial)) }, text = {
        Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(8.dp)) {
            files.forEachIndexed { i, (name, help) ->
                Row(Modifier.fillMaxWidth().selectable(format == i) { format = i; result = null }, Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
                    RadioButton(format == i, null)
                    Column {
                        Text(stringResource(name), fontWeight = FontWeight.Medium)
                        Text(stringResource(help), fontSize = 12.sp, color = Dim)
                    }
                }
            }
            FlowRow(Modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp)) {
                Button({ save(false) }, enabled = !busy) { Text(stringResource(R.string.save_downloads)) }
                OutlinedButton({ save(true) }, enabled = !busy) { Text(stringResource(R.string.share_file)) }
            }
            result?.let { Text(it, fontSize = 13.sp, color = Accent) }
        }
    })
}
