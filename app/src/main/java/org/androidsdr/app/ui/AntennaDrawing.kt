package org.androidsdr.app.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.TextMeasurer
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin
import org.androidsdr.app.objects
import org.json.JSONArray
import org.json.JSONObject

private val Copper = Color(0xFFFFB470)
private val Sheet = Color(0xFF1C3327)

private class Line(val kind: String, val at: List<FloatArray>, val thick: Float = 0f)
private fun JSONArray.point() = FloatArray(length()) { getDouble(it).toFloat() }
private fun JSONArray.points() = List(length()) { getJSONArray(it).point() }
private fun JSONArray.lines() = objects().map { Line(it.getString("cls"), it.getJSONArray("pts").points(), it.optDouble("d_mm", 0.0).toFloat()) }

private fun color(kind: String) = when (kind) { "wire" -> Copper; "feed" -> Accent; "metal" -> Color(0xFF9AA7BA); "substrate" -> Color(0xFF4E8A68); else -> Color(0xFF66758C) }

/** The antenna to scale, with its dimensions. A dimension goes on the outer side, clear of those before it. */
@Composable
fun AntennaDrawing(d: JSONObject, modifier: Modifier = Modifier) {
    val m = rememberTextMeasurer(64)
    val lines = remember(d) { d.getJSONArray("lines").lines() }
    val feeds = remember(d) { d.getJSONArray("feeds").points() }
    val marks = remember(d) { d.getJSONArray("marks").let { a -> List(a.length()) { a.getJSONArray(it).run { Triple(getJSONArray(0).point(), getJSONArray(1).point(), getString(2)) } } } }
    val texts = remember(d) { d.getJSONArray("texts").let { a -> List(a.length()) { a.getJSONArray(it).run { getJSONArray(0).point() to getString(1) } } } }
    val names = marks.map { native(it.third) }
    val all = lines.flatMap { it.at } + marks.flatMap { listOf(it.first, it.second) } + texts.map { it.first }
    if (all.isEmpty()) return
    val midX = (all.minOf { it[0] } + all.maxOf { it[0] }) / 2
    val midY = (all.minOf { it[1] } + all.maxOf { it[1] }) / 2
    val w = max(all.maxOf { it[0] } - all.minOf { it[0] }, 1e-6f)
    val h = max(all.maxOf { it[1] } - all.minOf { it[1] }, 1e-6f)
    BoxWithConstraints(modifier.fillMaxWidth()) {
        val side = if (maxWidth < 300.dp) 58f else 72f
        val k = min((maxWidth.value - 2 * side) / w, 270f / h)
        Canvas(Modifier.fillMaxWidth().height(max(130f, h * k + 118).dp).background(Plot, RoundedCornerShape(6.dp))) {
            fun at(p: FloatArray) = Offset(center.x + (p[0] - midX) * k * density, center.y - (p[1] - midY) * k * density)
            for (l in lines) {
                val path = Path().apply { l.at.forEachIndexed { i, p -> at(p).let { if (i == 0) moveTo(it.x, it.y) else lineTo(it.x, it.y) } } }
                if (l.kind == "substrate") drawPath(path, Sheet)
                val thick = when (l.kind) { "metal" -> 5.dp; "boom" -> 3.dp; "wire" -> 2.5.dp; else -> 2.dp }
                drawPath(path, color(l.kind), style = Stroke(thick.toPx(), cap = StrokeCap.Round, join = StrokeJoin.Round))
            }
            for (f in feeds) at(f).let { drawCircle(Plot, 6.dp.toPx(), it); drawCircle(Accent, 4.5.dp.toPx(), it) }
            dimensions(m, marks.mapIndexed { i, x -> Triple(at(x.first), at(x.second), names[i]) })
            val crowd = texts.size > 3 && texts[0].second.length > 2
            for ((p, t) in texts) at(p).let {
                if (crowd) rotate(-60f, Offset(it.x + 3.dp.toPx(), it.y - 6.dp.toPx())) { label(m, t, it.x + 3.dp.toPx(), it.y - 6.dp.toPx(), 0f, 0.5f, Color.White, halo = true) }
                else label(m, t, it.x - 6.dp.toPx(), it.y, 1f, 0.5f, Color.White, halo = true)
            }
        }
    }
}

private class Taken(val x: Float, val y: Float, val nx: Float, val ny: Float, val half: Float)

private fun DrawScope.dimensions(m: TextMeasurer, marks: List<Triple<Offset, Offset, String>>) {
    val u = density
    val used = mutableListOf<Taken>()
    for ((a, b, text) in marks) {
        val mid = (a + b) / 2f
        val length = hypot(b.x - a.x, b.y - a.y)
        val dx = if (length > 0) (b.x - a.x) / length else 1f
        val dy = if (length > 0) (b.y - a.y) / length else 0f
        var nx = -dy
        var ny = dx
        val out = (mid.x - center.x) * nx + (mid.y - center.y) * ny
        if (if (abs(out) < 2 * u) nx + ny < 0 else out < 0) { nx = -nx; ny = -ny }
        var off = 14 * u
        repeat(6) {
            val x = mid.x + nx * off
            val y = mid.y + ny * off
            if (used.any { t -> abs(nx * t.nx + ny * t.ny) > 0.95 && abs((x - t.x) * t.nx + (y - t.y) * t.ny) < 15 * u && abs((x - t.x) * -t.ny + (y - t.y) * t.nx) < length / 2 + t.half - 4 * u }) off += 18 * u
        }
        used += Taken(mid.x + nx * off, mid.y + ny * off, nx, ny, max(length / 2, 4 * u))
        val n = Offset(nx, ny)
        for (p in listOf(a, b)) drawLine(Dim.copy(alpha = 0.5f), p, p + n * (off + 3 * u))
        val from = a + n * off
        val to = b + n * off
        drawLine(Dim, from, to, u)
        if (length > 16 * u) for ((p, s) in listOf(from to 1f, to to -1f)) drawPath(Path().apply {
            moveTo(p.x, p.y)
            lineTo(p.x + (s * dx * 7 - dy * 2.5f) * u, p.y + (s * dy * 7 + dx * 2.5f) * u)
            lineTo(p.x + (s * dx * 7 + dy * 2.5f) * u, p.y + (s * dy * 7 - dx * 2.5f) * u)
            close()
        }, Dim)
        val steep = abs(ny) < 0.5f
        val at = mid + n * (off + (if (steep) 5 else 9) * u)
        label(m, text, at.x, at.y, if (!steep) 0.5f else if (nx > 0) 0f else 1f, 0.5f, Color.White, halo = true)
    }
}

/** The wires as mounted. A finger turns them, two change the size. The ring lies on the ground plane of the patterns, with its 0° of azimuth. */
@Composable
fun AntennaSolid(d: JSONObject, modifier: Modifier = Modifier) {
    val m = rememberTextMeasurer(16)
    val lines = remember(d) { d.getJSONArray("wires3d").lines() }
    val feeds = remember(d) { d.getJSONArray("feeds3d").points() }
    var turn by rememberSaveable { mutableFloatStateOf(0.6f) }
    var tilt by rememberSaveable { mutableFloatStateOf(0.35f) }
    var zoom by rememberSaveable { mutableFloatStateOf(1f) }
    val all = lines.flatMap { it.at }
    if (all.isEmpty()) return
    val middle = FloatArray(3) { i -> (all.minOf { it[i] } + all.maxOf { it[i] }) / 2 }
    val floor = all.minOf { it[2] }
    val reach = all.maxOf { p -> hypot(hypot(p[0] - middle[0], p[1] - middle[1]), p[2] - middle[2]) }.coerceAtLeast(1e-3f)
    val ring = max(all.maxOf { p -> hypot(p[0] - middle[0], p[1] - middle[1]) }, 0.35f * reach) * 1.12f
    Canvas(modifier.fillMaxWidth().height(300.dp).background(Plot, RoundedCornerShape(6.dp)).pointerInput(Unit) {
        detectTransformGestures { _, pan, scale, _ ->
            turn = (turn - pan.x / (110 * density)) % (2 * PI).toFloat()
            tilt = (tilt + pan.y / (110 * density)).coerceIn(-1.55f, 1.55f)
            zoom = (zoom * scale).coerceIn(0.5f, 6f)
        }
    }) {
        val scale = (min(size.width, size.height) / 2 - 22.dp.toPx()) / reach * zoom
        val (ca, sa, cp, sp) = floatArrayOf(cos(turn), sin(turn), cos(tilt), sin(tilt))
        /** Place on the screen, and how near it is: 1 the nearest, −1 the farthest. */
        fun at(x: Float, y: Float, z: Float): Triple<Float, Float, Float> {
            val a = x - middle[0]
            val b = y - middle[1]
            val c = z - middle[2]
            val near = (cp * (a * ca + b * sa) + sp * c) / reach
            val s = scale / (1 - near.coerceAtMost(2f) * 0.18f)
            return Triple(center.x + (b * ca - a * sa) * s, center.y - (cp * c - sp * (a * ca + b * sa)) * s, near)
        }
        fun at(p: FloatArray) = at(p[0], p[1], p[2])
        fun around(deg: Int, r: Float) = at(middle[0] + r * cos(deg * PI / 180).toFloat(), middle[1] + r * sin(deg * PI / 180).toFloat(), floor)
        for (a in 0 until 360 step 6) {
            val p = around(a, ring)
            val q = around(a + 6, ring)
            drawLine(Grid, Offset(p.first, p.second), Offset(q.first, q.second), 1.dp.toPx())
        }
        for (a in listOf(0, 90)) around(a, ring).let { p -> around(a + 180, ring).let { q -> drawLine(Grid, Offset(p.first, p.second), Offset(q.first, q.second), 1.dp.toPx()) } }
        around(0, ring * 1.12f).let { label(m, "0°", it.first, it.second, 0.5f, 0.5f, Accent, halo = true) }

        for (l in lines) if (l.kind == "substrate") drawPath(Path().apply { l.at.forEachIndexed { i, p -> at(p).let { if (i == 0) moveTo(it.first, it.second) else lineTo(it.first, it.second) } }; close() }, Sheet)
        val parts = lines.flatMap { l -> l.at.zipWithNext { p, q -> Triple(l, at(p), at(q)) } }.sortedBy { it.second.third + it.third.third }
        for ((l, p, q) in parts) {
            val near = ((p.third + q.third) / 2).coerceIn(-1f, 1f)
            val thick = (if (l.thick > 0) l.thick * scale else if (l.kind == "metal") 5.dp.toPx() else 2.dp.toPx()).coerceIn(2.dp.toPx(), 9.dp.toPx())
            val c = color(l.kind)
            val light = 0.68f + 0.32f * near            // what is behind is darker
            drawLine(Color(c.red * light, c.green * light, c.blue * light), Offset(p.first, p.second), Offset(q.first, q.second), thick, StrokeCap.Round)
        }
        for (f in feeds) at(f).let { drawCircle(Accent, 4.5.dp.toPx(), Offset(it.first, it.second)) }
    }
}
