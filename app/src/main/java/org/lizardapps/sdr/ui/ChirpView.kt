package org.lizardapps.sdr.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.View
import androidx.annotation.StringRes
import org.lizardapps.sdr.Lora
import org.lizardapps.sdr.R
import org.lizardapps.sdr.double
import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

fun JSONArray.ints() = IntArray(length()) { getInt(it) }

enum class Part(val color: Int, @param:StringRes val title: Int, @param:StringRes val help: Int) {
    PREAMBLE(0xFF4CC2FF.toInt(), R.string.lora_preamble, R.string.lora_help_preamble),
    SYNC(0xFFB48CFF.toInt(), R.string.lora_sync, R.string.lora_help_sync),
    SFD(0xFFFFB84D.toInt(), R.string.lora_sfd, R.string.lora_help_sfd),
    HEADER(0xFF3DDC97.toInt(), R.string.lora_header, R.string.lora_help_header),
    PAYLOAD(0xFFFF7AB6.toInt(), R.string.lora_payload, R.string.lora_help_payload),
}

/** A symbol of a packet, or a part of one. [at]: sample; [length]: in symbols; [index]: in the data. */
class Piece(val part: Part, val at: Double, val length: Double, val value: Int?, val index: Int?)

/** Where everything is in the samples of a packet. */
class PacketLayout(j: JSONObject) {
    val sf = j.getInt("sf")
    val bw = j.getInt("bw")
    val ns = j.getInt("symbol_samples")
    val inverted = j.getBoolean("inverted")
    val cfo = j.getDouble("cfo_hz")
    val start = j.getDouble("start")
    val sync = j.double("sync")?.toInt()
    val symbols = j.getJSONArray("symbols").ints()
    val pieces: List<Piece> = buildList {
        for (i in 0 until j.getInt("preamble")) add(Piece(Part.PREAMBLE, start + i * ns, 1.0, 0, null))
        for (i in 0..1) add(Piece(Part.SYNC, j.getDouble("sync_at") + i * ns, 1.0, sync?.let { (if (i == 0) it shr 4 else it and 15) * 8 }, null))
        for (i in 0..2) add(Piece(Part.SFD, j.getDouble("sfd") + i * ns, if (i < 2) 1.0 else 0.25, null, null))
        val at = j.getJSONArray("at")
        symbols.forEachIndexed { i, v -> add(Piece(if (i < 8) Part.HEADER else Part.PAYLOAD, at.getDouble(i), 1.0, v, i)) }
    }
}

/** A picture of [Lora.query] "chirps": frequency upwards, time to the right. */
class Chirps(a: Lora.Answer) {
    val json = a.json
    val rows = json.getInt("rows")
    val cols = json.getInt("cols")
    val win = json.getInt("win")
    val hop = json.getInt("hop")
    val from = json.getInt("from")
    val lo = json.getDouble("lo")
    val hi = json.getDouble("hi")
    val sf = json.getInt("sf")
    val bw = json.getInt("bw")
    val samples = json.getInt("samples")
    val dechirp = json.getBoolean("dechirp")
    val layout = if (json.has("start")) PacketLayout(json) else null
    val bitmap: Bitmap = Bitmap.createBitmap(IntArray(rows * cols) { CHIRP_COLORS[a.data[(rows - 1 - it / cols) * cols + it % cols].toInt() and 255] }, cols, rows, Bitmap.Config.ARGB_8888)
}

val CHIRP_COLORS = IntArray(256).also { p ->
    val at = floatArrayOf(0f, .14f, .3f, .45f, .6f, .78f, .92f, 1f)
    val color = intArrayOf(0x08081C, 0x142878, 0x1478C8, 0x1EC8BE, 0x6EE650, 0xFADC28, 0xFA6E1E, 0xFFFAEB)
    for (i in p.indices) {
        val t = i / 255f
        val k = (0..at.size - 2).last { t >= at[it] }
        val f = (t - at[k]) / (at[k + 1] - at[k])
        p[i] = listOf(16, 8, 0).fold(0xFF) { c, shift -> c shl 8 or (color[k] shr shift and 255).let { a -> (a + ((color[k + 1] shr shift and 255) - a) * f).roundToInt() } }
    }
}

private fun step(span: Double, count: Int) = ticks(0.0, span, count).getOrElse(1) { span }

/** The chirps of a packet, or the last ones of a channel: drag, pinch, tap a symbol; a double tap brings it near, or shows everything again. */
@SuppressLint("ViewConstructor")
class ChirpView(context: Context) : View(context) {
    var image: Chirps? = null
        set(value) {
            val other = value?.samples != field?.samples || value?.json?.opt("id") != field?.json?.opt("id")
            field = value
            if (other || b <= a) reset()
            invalidate()
        }
    /** The visible part, sharper. */
    var detail: Chirps? = null
        set(value) { field = value; invalidate() }
    var bands = true
    var values = true
    var ideal = false
    var selected: Int? = null                           // piece
        set(value) {
            if (field == value) return
            field = value
            image?.layout?.let { l -> value?.let(l.pieces::getOrNull)?.let { p -> if (p.at < a || p.at + l.ns > b) move(p.at + l.ns / 2 - (b - a) / 2) } }
            invalidate()
        }
    var onSelect: (Int?) -> Unit = {}
    var onRange: (Int, Int) -> Unit = { _, _ -> }

    private val density = resources.displayMetrics.density
    private var a = 0.0                                 // samples at the edges
    private var b = 0.0
    private var touch: Pair<Double, Double>? = null     // sample, frequency
    private val left = 34 * density
    private val top = 16 * density
    private val bottom = 16 * density
    private val plotWidth get() = max(1f, width - left)
    private val plotHeight get() = max(1f, height - top - bottom)
    private val smooth = Paint(Paint.FILTER_BITMAP_FLAG)
    private val fill = Paint()
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 11 * density; setShadowLayer(3 * density, 0f, 0f, 0xFF000000.toInt()) }
    private val src = Rect()
    private val dst = RectF()

    private fun x(s: Double) = (left + (s - a) / (b - a) * plotWidth).toFloat()
    private fun sample(x: Float) = a + (x - left) / plotWidth * (b - a)
    private fun low(i: Chirps) = if (i.dechirp) 0.0 else -i.bw / 2.0
    private fun y(i: Chirps, f: Double) = (top + plotHeight * (1 - (f - low(i)) / i.bw)).toFloat()

    fun reset() {
        a = 0.0
        b = (image?.samples ?: 1).toDouble()
        changed()
    }

    private fun changed() {
        invalidate()
        image?.let { onRange(max(0.0, floor(a)).toInt(), min(it.samples.toDouble(), ceil(b)).toInt()) }
    }

    private fun move(start: Double, span: Double = b - a) {
        val all = (image ?: return).samples.toDouble()
        val size = span.coerceIn(min(all, (1 shl image!!.sf) / 1.0), all)
        a = start.coerceIn(0.0, all - size)
        b = a + size
        changed()
    }

    private val drag = Drag(context, GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
        override fun onDown(e: MotionEvent) = true
        override fun onSingleTapUp(e: MotionEvent): Boolean {
            val i = image ?: return true
            val s = sample(e.x)
            touch = s to low(i) + (1 - (e.y - top) / plotHeight).coerceIn(0f, 1f) * i.bw
            i.layout?.let { l -> l.pieces.indexOfFirst { s >= it.at && s < it.at + it.length * l.ns }.takeIf { it >= 0 }.let { selected = it; onSelect(it) } }
            invalidate()
            performClick()
            return true
        }
        override fun onDoubleTap(e: MotionEvent): Boolean {
            val i = image ?: return true
            val near = 6.0 * (2 shl i.sf)
            if (b - a > near * 1.2) move(sample(e.x) - near / 2, near) else reset()
            return true
        }
    })) {
        val s = sample(it.x)
        val span = (b - a) / it.scale
        move(s - (it.x + it.dx - left) / plotWidth * span, span)
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        drag.onTouchEvent(event)
        parent.requestDisallowInterceptTouchEvent(true)
        return true
    }

    private fun picture(canvas: Canvas, i: Chirps) {
        // a column is the mean of its window, so it belongs to the middle of it
        val first = i.from + (i.win - i.hop) / 2.0
        src.set(0, 0, i.cols, i.rows)
        dst.set(x(first), top, x(first + i.cols.toDouble() * i.hop), top + plotHeight)
        canvas.drawBitmap(i.bitmap, src, dst, smooth)
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(0xFF05070A.toInt())
        val i = image ?: return
        if (b <= a) return
        val right = left + plotWidth
        val floor = top + plotHeight
        canvas.save()
        canvas.clipRect(left, 0f, right, floor)
        picture(canvas, i)
        detail?.let { if (it.dechirp == i.dechirp && it.sf == i.sf) picture(canvas, it) }
        i.layout?.let { overlay(canvas, i, it, floor) }
        touch?.let { (s, f) ->
            line.color = 0x80FFFFFF.toInt()
            line.strokeWidth = density
            canvas.drawLine(x(s), top, x(s), floor, line)
            canvas.drawLine(left, y(i, f), right, y(i, f), line)
        }
        canvas.restore()

        text.color = 0xFF94A1B5.toInt()
        text.textAlign = Paint.Align.RIGHT
        for (f in ticks(low(i), low(i) + i.bw, 5)) canvas.drawText(fixed(f / 1000, if (i.bw % 1000 != 0) 1 else 0), left - 4 * density, y(i, f).coerceIn(top + 8 * density, floor) + 3 * density, text)
        canvas.drawText("kHz", left - 4 * density, 11 * density, text)
        val origin = i.layout?.start ?: 0.0
        val perMs = 2 * i.bw / 1000.0
        val gap = step((b - a) / perMs, max(3, (plotWidth / (80 * density)).toInt()))
        text.textAlign = Paint.Align.CENTER
        var t = ceil((a - origin) / perMs / gap) * gap
        while (origin + t * perMs <= b) {
            canvas.drawText(fixed(t, if (gap < 0.1) 2 else if (gap < 1) 1 else 0) + " ms", x(origin + t * perMs).coerceIn(left + 14 * density, maxOf(left + 14 * density, right - 20 * density)), height - 4 * density, text)
            t += gap
        }
        touch?.let { (s, f) ->
            text.textAlign = Paint.Align.RIGHT
            text.color = 0xFFFFFFFF.toInt()
            canvas.drawText(String.format(Locale.US, "%.2f ms  %.2f kHz", (s - origin) / perMs, f / 1000) + if (i.dechirp) "  ≈ ${tone(i, f)}" else "", right - 6 * density, floor - 22 * density, text)
        }
    }

    /** The symbol whose tone is [f], in a dechirped picture. */
    private fun tone(i: Chirps, f: Double): Int {
        val n = 1 shl i.sf
        val cfo = i.layout?.run { if (inverted) -cfo else cfo } ?: 0.0
        return Math.floorMod(((f - cfo) / i.bw * n).roundToInt(), n)
    }

    private fun overlay(canvas: Canvas, i: Chirps, l: PacketLayout, floor: Float) {
        val wide = l.ns / (b - a) * plotWidth
        var k = 0
        while (bands && k < l.pieces.size) {                // one band for the symbols of each part
            val p = l.pieces[k].part
            val last = l.pieces.indexOfLast { it.part == p }
            val x0 = x(l.pieces[k].at)
            val x1 = x(l.pieces[last].run { at + length * l.ns })
            fill.color = p.color and 0xFFFFFF or 0x20000000
            canvas.drawRect(x0, top, x1, floor, fill)
            fill.color = p.color
            canvas.drawRect(x0, top - 3 * density, x1, top, fill)
            text.color = p.color
            text.textAlign = Paint.Align.LEFT
            val name = resources.getString(p.title)
            if (min(x1, width.toFloat()) - max(x0, left) > text.measureText(name)) canvas.drawText(name, max(x0, left) + 2 * density, top - 5 * density, text)
            k = last + 1
        }
        line.strokeWidth = 1f
        line.color = 0x40FFFFFF
        if (bands && wide > 5 * density) for (p in l.pieces) x(p.at).let { canvas.drawLine(it, top, it, floor, line) }
        selected?.let(l.pieces::getOrNull)?.let { p ->
            line.color = 0xFFFFFFFF.toInt()
            line.strokeWidth = 2 * density
            canvas.drawRect(x(p.at), top, x(p.at + p.length * l.ns), floor - density, line)
        }
        if (ideal) {
            line.color = 0xFFFFFFFF.toInt()
            line.strokeWidth = 1.2f * density
            val sign = if (l.inverted) -1 else 1
            val n = (1 shl l.sf).toDouble()
            fun segment(s0: Double, f0: Double, s1: Double, f1: Double) = canvas.drawLine(x(s0), y(i, f0), x(s1), y(i, f1), line)
            for (p in l.pieces) {
                val end = p.at + p.length * l.ns
                if (end < a || p.at > b) continue
                if (i.dechirp) {
                    val f = ((p.value ?: continue) / n * l.bw + sign * l.cfo).mod(l.bw.toDouble())
                    segment(p.at, f, end, f)
                } else if (p.part == Part.SFD) {
                    segment(p.at, sign * l.bw / 2.0 + l.cfo, end, sign * (l.bw / 2.0 - p.length * l.bw) + l.cfo)
                } else {
                    val u = (p.value ?: continue) / n
                    segment(p.at, sign * (u - 0.5) * l.bw + l.cfo, p.at + (1 - u) * l.ns, sign * l.bw / 2.0 + l.cfo)
                    if (u > 0) segment(p.at + (1 - u) * l.ns, -sign * l.bw / 2.0 + l.cfo, end, sign * (u - 0.5) * l.bw + l.cfo)
                }
            }
        }
        text.textAlign = Paint.Align.CENTER
        if (values && wide > 26 * density) for (p in l.pieces) {
            val x = x(p.at + l.ns / 2.0)
            if (p.value == null || x < left || x > width) continue
            fill.color = 0xCC05070A.toInt()
            canvas.drawRect(x - 14 * density, floor - 15 * density, x + 14 * density, floor - density, fill)
            text.color = p.part.color
            canvas.drawText("${p.value}", x, floor - 4 * density, text)
        }
    }
}

/** Lines that arrive from the bottom of a ring: the newest is drawn on top. */
internal class Rows(val bins: Int, val size: Int) {
    val bitmap: Bitmap = Bitmap.createBitmap(bins, size, Bitmap.Config.ARGB_8888).apply { eraseColor(CHIRP_COLORS[0]) }
    private var next = size - 1                         // row of the next line, going up
    private val row = IntArray(bins)
    private val src = Rect()
    private val dst = RectF()

    fun add(color: (Int) -> Int) {
        for (i in 0 until bins) row[i] = CHIRP_COLORS[color(i).coerceIn(0, 255)]
        bitmap.setPixels(row, 0, bins, 0, next, bins, 1)
        next = if (next == 0) size - 1 else next - 1
    }

    fun draw(canvas: Canvas, x: Float, y: Float, w: Float, h: Float, paint: Paint) {
        val first = next + 1
        val cut = h * (size - first) / size
        src.set(0, first, bins, size)
        dst.set(x, y, x + w, y + cut)
        if (first < size) canvas.drawBitmap(bitmap, src, dst, paint)
        src.set(0, 0, bins, first)
        dst.set(x, y + cut, x + w, y + h)
        canvas.drawBitmap(bitmap, src, dst, paint)
    }
}

/** What arrives in the channel: at the left its spectrum, 100 lines a second; at the right its symbols, dechirped: each one received is a dot. */
class LiveView(context: Context) : View(context) {
    private val density = resources.displayMetrics.density
    private var lines: Rows? = null
    private var symbols: Rows? = null
    private var sf = 0
    private var bw = 125_000
    private var receiving = false
    private var channel = 0.0
    private var ground = -1f
    private val smooth = Paint(Paint.FILTER_BITMAP_FLAG)
    private val sharp = Paint()
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 11 * density; color = 0xFF94A1B5.toInt() }

    /** An answer to "live". */
    fun add(a: Lora.Answer) {
        val j = a.json
        val n = j.getInt("lines")
        val bins = j.getInt("bins")
        if (lines?.bins != bins || channel != j.getDouble("freq_hz")) { lines = Rows(bins, 400); ground = -1f }
        channel = j.getDouble("freq_hz")
        bw = j.getInt("bw")
        receiving = j.getBoolean("receiving")
        for (k in 0 until n) {
            val sorted = IntArray(bins) { a.data[k * bins + it].toInt() and 255 }.apply { sort() }
            val level = sorted[bins / 4].toFloat()
            ground = if (ground < 0) level else ground + (level - ground) * if (level < ground) 0.2f else 0.01f        // half dB
            lines!!.add { (((a.data[k * bins + it].toInt() and 255) - ground + 4) * 255 / 70).toInt() }
        }
        val count = j.getInt("symbols")
        val wide = j.getInt("symbol_bins")
        if (wide > 0 && (symbols?.bins != wide || sf != j.getInt("sf"))) symbols = Rows(wide, 96)
        sf = j.getInt("sf")
        for (k in 0 until count) symbols!!.add { a.data[n * bins + k * wide + it].toInt() and 255 }
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(0xFF05070A.toInt())
        val l = lines ?: return
        val top = 16 * density
        val gap = 6 * density
        val half = (width - gap) / 2
        val h = height - 2 * top
        l.draw(canvas, 0f, top, half, h, smooth)
        symbols?.draw(canvas, half + gap, top, half, h, sharp)
        text.textAlign = Paint.Align.LEFT
        canvas.drawText(String.format(Locale.US, "%.4f MHz", channel / 1e6), 4 * density, height - 4 * density, text)
        text.textAlign = Paint.Align.RIGHT
        canvas.drawText("±${fixed(bw / 2000.0)} kHz", half, height - 4 * density, text)
        if (sf == 0) return
        text.color = if (receiving) Part.HEADER.color else 0xFF94A1B5.toInt()
        canvas.drawText("SF$sf" + if (receiving) "  ●" else "", width - 4 * density, height - 4 * density, text)
        text.color = 0xFF94A1B5.toInt()
        text.textAlign = Paint.Align.LEFT
        canvas.drawText("0 … ${(1 shl sf) - 1}", half + gap, height - 4 * density, text)
    }
}
