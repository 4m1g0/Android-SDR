package org.lizardapps.sdr.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Fill
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.TextMeasurer
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.util.Locale
import kotlin.math.PI
import kotlin.math.atan2
import kotlin.math.ceil
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.hypot
import kotlin.math.log10
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sin

/*
 * Charts with one style: dark ground, thin grid, labels on every axis, and the values under the finger. A touch or a horizontal drag moves the
 * readout; a vertical drag still scrolls the page.
 */

val Plot = Color(0xFF070B12)
val Grid = Color(0xFF243040)
val Axis = Color(0xFF52617A)
val Dim = Color(0xFF94A1B5)
/** Colours of the curves that cross each other: only a few hues stay apart for everybody. */
val Hues = listOf(Color(0xFF3EA6F0), Color(0xFFF0943A), Color(0xFF16C79A))

/** A measured value of a polar chart. [hollow]: only a limit. */
class Dot(val angle: Double, val value: Double, val hollow: Boolean)
class Curve(val name: String, val color: Color, val y: List<Double>, val dashed: Boolean = false, val dots: List<Dot> = emptyList())
/** A shaded part of the horizontal axis. */
class Zone(val name: String, val color: Color, val from: Double, val to: Double)

/** With a true minus sign, and no "-0". */
fun fixed(v: Double, decimals: Int = 1): String = String.format(Locale.US, "%.${decimals}f", v).let { if (it.toDouble() == 0.0) it.removePrefix("-") else it.replace('-', '−') }

@Composable
fun Legend(curves: List<Curve>, zones: List<Zone> = emptyList()) {
    if (curves.size + zones.size < 2) return
    FlowRow(Modifier.padding(bottom = 6.dp), Arrangement.spacedBy(14.dp)) {
        for (c in curves) Row(verticalAlignment = Alignment.CenterVertically) {
            Canvas(Modifier.size(18.dp, 10.dp)) { drawLine(c.color, Offset(0f, center.y), Offset(size.width, center.y), 2.5.dp.toPx(), pathEffect = if (c.dashed) dashes() else null) }
            Text(c.name, Modifier.padding(start = 5.dp), fontSize = 12.sp, color = Dim)
        }
        for (z in zones) Row(verticalAlignment = Alignment.CenterVertically) {
            Canvas(Modifier.size(18.dp, 10.dp)) { drawRect(z.color) }
            Text(z.name, Modifier.padding(start = 5.dp), fontSize = 12.sp, color = Dim)
        }
    }
}

/** Round numbers between two values. */
fun ticks(low: Double, high: Double, count: Int): List<Double> {
    val raw = (high - low) / count
    val p = 10.0.pow(floor(log10(raw)))
    val step = listOf(1, 2, 5, 10).first { it * p >= raw * 0.999 } * p
    return generateSequence(ceil(low / step - 1e-9)) { it + 1 }.map { it * step }.takeWhile { it <= high + step * 1e-9 }.toList()
}

private fun DrawScope.dashes() = PathEffect.dashPathEffect(floatArrayOf(5.dp.toPx(), 4.dp.toPx()))

/** Text at a point: [ax], [ay] say which part of the text is there, 0 = its left or top, 1 = its right or bottom. [halo]: readable over the lines. */
fun DrawScope.label(m: TextMeasurer, text: String, x: Float, y: Float, ax: Float, ay: Float, color: Color = Dim, size: TextUnit = 11.sp, halo: Boolean = false) {
    val t = m.measure(text, TextStyle(fontSize = size))
    val at = Offset(x - ax * t.size.width, y - ay * t.size.height)
    if (halo) drawText(t, Plot, at, drawStyle = Stroke(4.dp.toPx(), join = StrokeJoin.Round))
    drawText(t, color, at, drawStyle = Fill)            // said aloud, or the stroke of the halo stays in the paint
}

/** The values, in a box in the corner opposite to the finger. */
private fun DrawScope.readout(m: TextMeasurer, text: AnnotatedString, finger: Float, left: Float, right: Float, top: Float) {
    val t = m.measure(text, TextStyle(fontSize = 12.sp, lineHeight = 16.sp))
    val pad = 6.dp.toPx()
    val w = t.size.width + 2 * pad
    val x = if (finger < (left + right) / 2) right - w else left
    drawRoundRect(Color(0xF01B2636), Offset(x, top), Size(w, t.size.height + 2 * pad), CornerRadius(pad))
    drawText(t, Color.White, Offset(x + pad, top + pad))
}

private fun values(title: String, curves: List<Curve>, value: (Curve) -> String) = buildAnnotatedString {
    append(title)
    for (c in curves) {
        append("\n")
        withStyle(SpanStyle(c.color)) { append(if (c.dashed) "╌ " else "● ") }
        append("${c.name}: ${value(c)}")
    }
}

/** Calls [set] where the finger touches or goes; a drag that starts vertical is left to the page. */
private fun Modifier.finger(set: (Offset) -> Unit) = pointerInput(Unit) { detectTapGestures { set(it) } }
    .pointerInput(Unit) { detectHorizontalDragGestures({ set(it) }) { change, _ -> change.consume(); set(change.position) } }

/** Curves against [x], evenly spaced. [mark]: a vertical line with its name; [limits]: dashed horizontal lines. */
@Composable
fun LineChart(x: List<Double>, curves: List<Curve>, low: Double, high: Double, xName: String, yName: String, value: (Double) -> String, modifier: Modifier = Modifier,
    marks: List<Double> = ticks(low, high, 5), mark: Pair<Double, String>? = null, limits: List<Double> = emptyList(), zones: List<Zone> = emptyList()) {
    val m = rememberTextMeasurer(64)
    var at by remember { mutableStateOf<Float?>(null) }
    Legend(curves, zones)
    Canvas(modifier.fillMaxWidth().height(220.dp).background(Plot, RoundedCornerShape(6.dp)).finger { at = it.x }) {
        val left = 36.dp.toPx()
        val right = size.width - 10.dp.toPx()
        if (right <= left) return@Canvas                // no width for a moment, while the screen turns
        val top = 28.dp.toPx()
        val bottom = size.height - 32.dp.toPx()
        fun px(v: Double) = (left + (v - x.first()) / (x.last() - x.first()) * (right - left)).toFloat()
        fun py(v: Double) = (top + (high - v) / (high - low) * (bottom - top)).toFloat()
        for (z in zones) {
            val a = px(z.from).coerceIn(left, right)
            val b = px(z.to).coerceIn(left, right)
            if (b > a) drawRect(z.color, Offset(a, top), Size(b - a, bottom - top))
        }
        for (v in marks) {
            drawLine(if (v == 0.0 && low < 0) Axis else Grid, Offset(left, py(v)), Offset(right, py(v)))
            label(m, short(v), left - 5.dp.toPx(), py(v), 1f, 0.5f)
        }
        for (v in ticks(x.first(), x.last(), if (size.width < 300.dp.toPx()) 3 else 5)) {
            drawLine(Grid, Offset(px(v), top), Offset(px(v), bottom))
            label(m, short(v), px(v), bottom + 3.dp.toPx(), if (px(v) > right - 12.dp.toPx()) 0.8f else 0.5f, 0f)
        }
        for (v in limits) drawLine(Axis, Offset(left, py(v)), Offset(right, py(v)), 1.dp.toPx(), pathEffect = dashes())
        label(m, yName, 6.dp.toPx(), 3.dp.toPx(), 0f, 0f)
        label(m, xName, right, size.height - 2.dp.toPx(), 1f, 1f)
        if (mark != null) {
            drawLine(Color.White.copy(alpha = 0.6f), Offset(px(mark.first), top), Offset(px(mark.first), bottom), 1.dp.toPx())
            label(m, mark.second, px(mark.first).coerceIn(left + 30.dp.toPx(), right - 30.dp.toPx()), 3.dp.toPx(), 0.5f, 0f, Color.White)
        }
        clipRect(left, top, right, bottom) {
            for (c in curves.reversed()) drawPath(Path().apply {
                c.y.forEachIndexed { i, v ->
                    val y = py(v.coerceIn(low - (high - low), high + (high - low)))
                    if (i == 0) moveTo(px(x[i]), y) else lineTo(px(x[i]), y)
                }
            }, c.color, style = Stroke(2.dp.toPx(), join = StrokeJoin.Round, pathEffect = if (c.dashed) dashes() else null))
        }
        val finger = at ?: return@Canvas
        val u = ((finger - left) / (right - left)).toDouble().coerceIn(0.0, 1.0) * (x.size - 1)
        val k = min(u.toInt(), x.size - 2)
        fun mix(l: List<Double>) = l[k] * (1 - (u - k)) + l[k + 1] * (u - k)
        val here = px(mix(x))
        drawLine(Color.White, Offset(here, top), Offset(here, bottom), 1.dp.toPx())
        for (c in curves) mix(c.y).let { if (it in low..high) dot(here, py(it), c.color, false) }
        readout(m, values("${String.format(Locale.US, "%.2f", mix(x))} $xName", curves) { value(mix(it.y)) }, here, left, right, top)
    }
}

private fun short(v: Double): String = v.toBigDecimal().round(java.math.MathContext(8)).stripTrailingZeros().toPlainString().replace('-', '−')

private fun DrawScope.dot(x: Float, y: Float, color: Color, hollow: Boolean) {
    drawCircle(Plot, 6.dp.toPx(), Offset(x, y))
    drawCircle(if (hollow) Plot else color, 4.5.dp.toPx(), Offset(x, y))
    if (hollow) drawCircle(color, 4.dp.toPx(), Offset(x, y), style = Stroke(1.5.dp.toPx()))
}

/**
 * Gain in every direction, on rings of 5 dB. The values of the curves are evenly spaced around the circle. [elevation]: a vertical cut, with 0° at the
 * right and the zenith on top; otherwise seen from above, clockwise from 0° on top. [direction] names an angle of the curve.
 */
@Composable
fun PolarChart(curves: List<Curve>, peak: Double, elevation: Boolean, unit: String, direction: (Int) -> String, below: String, modifier: Modifier = Modifier, depth: Double = 35.0) {
    val m = rememberTextMeasurer(64)
    var at by remember { mutableStateOf<Offset?>(null) }
    val count = curves.first().y.size
    val step = 360.0 / count
    val top = ceil(peak / 5 + 0.01) * 5
    Legend(curves)
    Canvas(modifier.fillMaxWidth().height(300.dp).background(Plot, RoundedCornerShape(6.dp)).finger { at = it }) {
        val radius = min(size.width, size.height) / 2 - 24.dp.toPx()
        fun r(v: Double) = ((v - top + depth) / depth).coerceAtLeast(0.0).toFloat() * radius
        fun to(deg: Double, r: Float): Offset {
            val a = (if (elevation) deg else 90 - deg) * PI / 180
            return Offset(center.x + r * cos(a).toFloat(), center.y - r * sin(a).toFloat())
        }
        for (k in 0 until (depth / 5).toInt()) drawCircle(if (k == 0) Axis else Grid, r(top - 5 * k), center, style = Stroke(1f))
        for (a in 0 until 360 step 30) {
            drawLine(if (a % 90 == 0) Axis else Grid, center, to(a.toDouble(), radius))
            val name = if (!elevation) a else if (a <= 90) a else if (a <= 270) 180 - a else a - 360
            to(a.toDouble(), radius + 13.dp.toPx()).let { label(m, "$name°".replace('-', '−'), it.x, it.y, 0.5f, 0.5f) }
        }
        fun path(c: Curve) = Path().apply {
            c.y.forEachIndexed { i, v -> to(i * step, r(v)).let { if (i == 0) moveTo(it.x, it.y) else lineTo(it.x, it.y) } }
            close()
        }
        for (c in curves.reversed()) {
            if (curves.size == 1) drawPath(path(c), c.color.copy(alpha = 0.13f))
            drawPath(path(c), c.color, style = Stroke(2.dp.toPx(), join = StrokeJoin.Round, pathEffect = if (c.dashed) dashes() else null))
        }
        for (c in curves) for (d in c.dots) to(d.angle, r(d.value)).let { dot(it.x, it.y, c.color, d.hollow) }
        for (k in 0 until (depth / 10).toInt() + 1) to(if (elevation) 75.0 else 15.0, r(top - 10 * k)).let {
            label(m, fixed(top - 10 * k, 0) + if (k == 0) " $unit" else "", it.x, it.y, if (k == 0) 0.5f else 0f, 0.5f, Color.White, 10.sp, halo = true)
        }
        val f = (at ?: return@Canvas) - center
        if (hypot(f.x, f.y) < 4.dp.toPx()) return@Canvas
        val deg = (if (elevation) atan2(-f.y, f.x) else atan2(f.x, -f.y)) * 180 / PI
        val i = ((deg + 360) / step).roundToInt() % count
        drawLine(Color.White, center, to(i * step, radius), 1.dp.toPx())
        for (c in curves) to(i * step, r(c.y[i])).let { dot(it.x, it.y, c.color, false) }
        val text = values(direction((i * step).roundToInt()), curves) { if (it.y[i] <= -40) below else "${fixed(it.y[i])} $unit" }
        val pad = 6.dp.toPx()
        readout(m, text, center.x + f.x, pad, size.width - pad, if (f.y < 0) size.height - m.measure(text, TextStyle(fontSize = 12.sp, lineHeight = 16.sp)).size.height - 3 * pad else pad)
    }
}
