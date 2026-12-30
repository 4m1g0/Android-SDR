package org.lizardapps.sdr.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Rect
import android.graphics.RectF
import android.graphics.Shader
import android.view.Choreographer
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.View
import org.lizardapps.sdr.AppId
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.History
import org.lizardapps.sdr.Native
import org.lizardapps.sdr.Phase
import org.lizardapps.sdr.Radio
import org.lizardapps.sdr.Rewind
import org.lizardapps.sdr.RewindInfo
import org.lizardapps.sdr.SweepHistory
import org.lizardapps.sdr.SweepLine
import java.util.Locale
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.log10
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.roundToLong

/**
 * Spectrum and waterfall. Drag moves along the band, pinch zooms. Tap tunes; in the analyzer, whose band is the swept range, it gives the
 * frequency to [onTap].
 * In the radio, moving along the waterfall goes back in time (see [Rewind]).
 * The waterfall is a stack of small bitmaps, so each new line uploads only one of them to the GPU.
 */
class SpectrumView(context: Context) : View(context) {
    /** A channel over the spectrum and the waterfall. [center]: with a line in the middle. [dashed]: something seen there, not a channel that is listened to. */
    class Mark(val freq: Double, val width: Double, val color: Int, val strong: Boolean = false, val label: String? = null, val center: Boolean = false, val dashed: Boolean = false)

    private class Tile(var center: Double, var span: Double) {
        val bitmap: Bitmap = Bitmap.createBitmap(BINS, ROWS, Bitmap.Config.ARGB_8888)
        var used = 0                                    // rows filled, from the bottom up
    }

    var onTap: ((Double) -> Unit)? = null
    /** Null: only what is tuned is marked. */
    var marks: List<Mark>? = null
    /** The band is what the application needs: a drag does not retune it. */
    var still = false
    private val density = resources.displayMetrics.density
    private val line = FloatArray(BINS)
    private val row = IntArray(BINS)
    private val tiles = ArrayDeque<Tile>()              // newest first
    private val meta = DoubleArray(3)
    private var lineCenter = 0.0
    private var lineSpan = 0.0                          // 0: nothing received yet
    private var home = 0.0 to 0.0                       // centre and width of the whole band when it was last shown
    private var floorDb = -90f
    private var viewCenter = 0.0
    private var viewSpan = 0.0
    private var lastVfo = 0.0
    private var points = FloatArray(0)
    private val tape = RewindInfo()
    private val pastLine = FloatArray(BINS)
    private val pastRows by lazy { PastRows(this, PALETTE, RANGE_DB, Native::rewindRows) }
    private var sweepAt: Long? = null                   // the moment of the past of the analyzer that is drawn
    private var sweepLines = emptyList<SweepLine>()
    private val sweepBitmap by lazy { Bitmap.createBitmap(BINS, SWEEPS, Bitmap.Config.ARGB_8888) }
    private var along = 0                               // of the drag: 1 = the band, 2 = time
    private var downX = 0f
    private var downY = 0f
    private var rest = 0f                               // of a line, when moving in time
    private val src = Rect()
    private val dst = RectF()

    private val trace = Paint().apply { color = 0xFF4FC3F7.toInt(); strokeWidth = 1.2f * density; isAntiAlias = true }
    private val grid = Paint().apply { color = 0x30FFFFFF }
    private val text = Paint().apply { color = 0xB0FFFFFF.toInt(); textSize = 11 * density; isAntiAlias = true }
    private val band = Paint().apply { color = 0x38FFB74D }
    private val tuned = Paint().apply { color = 0xFFFFB74D.toInt(); strokeWidth = 1.5f * density }
    private val area = Paint()
    private var areaTop = 0f
    private var gradient: LinearGradient? = null
    private val edge = Paint().apply { style = Paint.Style.STROKE; strokeWidth = density }
    private val broken = Paint().apply { style = Paint.Style.STROKE; strokeWidth = 1.3f * density; pathEffect = DashPathEffect(floatArrayOf(5 * density, 4 * density), 0f) }
    private val name = Paint().apply { textSize = 10 * density; isAntiAlias = true; isFakeBoldText = true; textAlign = Paint.Align.CENTER }
    private val shape = Path()
    private val now = Paint().apply { color = Color.WHITE; strokeWidth = 1.5f * density }
    private val smooth = Paint(Paint.FILTER_BITMAP_FLAG)

    private val sweep get() = Radio.state.value.app == AppId.SWEEP
    /** Width and centre of all there is to see. */
    private val rate get() = if (sweep) Feeds.sweep.value.run { stop - start } else Radio.state.value.rate.toDouble()
    private val middle get() = if (sweep) Feeds.sweep.value.run { (start + stop) / 2 } else if (past) tape.center else Radio.state.value.center
    private val radio get() = Radio.state.value.run { app == AppId.FM && phase == Phase.RUNNING }
    private val past get() = tape.past && radio
    private val rowHeight get() = 1.5f * density
    /** Lines newer than the one being heard that are in sight. */
    private val ahead get() = (height * 0.17f / rowHeight).toLong()

    private val taps = GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
        override fun onDown(e: MotionEvent) = true

        override fun onSingleTapUp(e: MotionEvent): Boolean {
            val s = Radio.state.value
            // The dial of an SSB signal is at one edge of it: a fine grid; the rest go to their channel.
            val tap = onTap
            if (tap != null) tap(frequency(e.x)) else Radio.tune((frequency(e.x) / s.step).roundToLong() * s.step.toDouble())
            performClick()
            return true
        }

    })

    private val drag = Drag(context, taps) {
        if (along == 0) along = if (it.fingers == 1 && radio && tape.head > 0 && abs(it.y - downY) > abs(it.x - downX)) 2 else 1
        if (along == 2) moveTime(it.dy)
        else if (it.fingers == 1) {
            move(viewCenter - it.dx * viewSpan / width)
        } else {                                        // two fingers stay inside the captured band: they never retune the dongle
            val f = frequency(it.x)
            viewSpan = (viewSpan / it.scale).coerceIn(rate / if (sweep) 200 else 32, rate)
            val reach = (rate - viewSpan) / 2
            viewCenter = (f - ((it.x + it.dx) / width - 0.5) * viewSpan).coerceIn(middle - reach, middle + reach)
            invalidate()
        }
    }

    private fun frequency(x: Float) = viewCenter + (x / width - 0.5) * viewSpan
    private fun x(hz: Double) = ((hz - viewCenter) / viewSpan + 0.5).toFloat() * width

    private fun move(center: Double) {
        val reach = (rate - viewSpan) / 2
        invalidate()
        viewCenter = center
        if (sweep || past || still) {                   // the past is what it is
            viewCenter = center.coerceIn(middle - reach, middle + reach)
            return
        }
        val c = Radio.state.value.center
        if (center < c - reach) Radio.pan(center + reach) else if (center > c + reach) Radio.pan(center - reach)
        viewCenter = viewCenter.coerceIn(middle - reach - 1, middle + reach + 1)
        lastVfo = Radio.state.value.vfo                 // pushed by the edge: do not jump to it
    }

    private fun moveTime(dy: Float) {
        rest += dy / rowHeight
        val lines = rest.toLong()
        if (lines == 0L) return
        rest -= lines
        tape.read()
        val to = (if (tape.past) tape.pos else tape.head - ahead) + lines
        if (lines > 0 && to >= tape.head - ahead) Rewind.live() else Rewind.seekSlot(to)
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN) { along = 0; rest = 0f; downX = event.x; downY = event.y }
        drag.onTouchEvent(event)
        parent.requestDisallowInterceptTouchEvent(true)
        return true
    }

    /** Draws only when there is something new: about 37 times a second, not at the 144 Hz of the screen. */
    private val frame = object : Choreographer.FrameCallback {
        override fun doFrame(time: Long) {
            if (radio) {
                val was = if (past) tape.pos else -1
                tape.read()
                if ((if (past) tape.pos else -1) != was) invalidate()
            }
            if (sweep && History.past.value.at != sweepAt) loadSweeps()
            if (Radio.state.value.phase == Phase.RUNNING && takeLines()) invalidate()
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        Choreographer.getInstance().postFrameCallback(frame)
    }

    override fun onWindowVisibilityChanged(visibility: Int) {
        super.onWindowVisibilityChanged(visibility)
        if (!isInEditMode) Rewind.visible(visibility == VISIBLE)
    }

    override fun onDetachedFromWindow() {
        Choreographer.getInstance().removeFrameCallback(frame)
        super.onDetachedFromWindow()
    }

    private fun loadSweeps() {
        sweepAt = History.past.value.at
        sweepLines = sweepAt?.let { SweepHistory.until(middle, rate, it, SWEEPS) }.orEmpty()
        for ((r, l) in sweepLines.withIndex()) {
            for (i in 0 until BINS) row[i] = PALETTE[((db(l, i) - floorDb + 4) * (255f / RANGE_DB)).toInt().coerceIn(0, 255)]
            sweepBitmap.setPixels(row, 0, BINS, 0, r, BINS, 1)
        }
        invalidate()
    }

    private fun db(l: SweepLine, bin: Int) = PastRows.FLOOR + (l.levels[bin].toInt() and 255) * PastRows.STEP

    private fun takeLines(): Boolean {
        var any = false
        while (true) {
            if (!Native.nextLine(line, meta)) return any
            any = true
            val center = meta[0]
            if (lineSpan != meta[1]) tiles.clear()          // another application or range
            lineCenter = center
            lineSpan = meta[1]
            val sample = FloatArray(BINS / 16) { line[it * 16 + 5] }.apply { sort() }
            val level = sample[sample.size / 4]
            floorDb = if (tiles.isEmpty()) level else floorDb + (level - floorDb) * 0.05f
            if (meta[2] != 0.0) continue                    // a sweep that goes on: only the trace
            if (sweep) SweepHistory.add(middle, rate, Feeds.sweep.value.signals, System.currentTimeMillis()) {
                ByteArray(BINS) { ((line[it] - PastRows.FLOOR) / PastRows.STEP).roundToInt().coerceIn(0, 255).toByte() }
            }
            var tile = tiles.firstOrNull()
            if (tile == null || tile.used == ROWS || tile.center != center) {
                tile = if (tiles.size >= TILES) tiles.removeLast().also { it.center = center; it.span = lineSpan; it.used = 0 } else Tile(center, lineSpan)
                tiles.addFirst(tile)
            }
            for (i in 0 until BINS) row[i] = PALETTE[((line[i] - floorDb + 4) * (255f / RANGE_DB)).toInt().coerceIn(0, 255)]
            tile.used++
            tile.bitmap.setPixels(row, 0, BINS, 0, ROWS - tile.used, BINS, 1)
        }
    }

    override fun onDraw(canvas: Canvas) {
        val s = Radio.state.value
        val whole = (if (sweep) middle else 0.0) to rate
        if (whole != home) {
            home = whole
            viewSpan = rate
            viewCenter = middle
            lastVfo = s.vfo
            if (lineSpan != 0.0 && abs(lineSpan - rate) > 1) { tiles.clear(); lineSpan = 0.0 }
        }
        if (!sweep && s.vfo != lastVfo) {                         // tuned from outside: keep it in sight
            lastVfo = s.vfo
            if (abs(s.vfo - viewCenter) > viewSpan * 0.48) viewCenter = s.vfo
        }
        val reach = (rate - viewSpan) / 2
        viewCenter = viewCenter.coerceIn(middle - reach - 1, middle + reach + 1)

        val w = width.toFloat()
        val axis = 18 * density
        val top = height * 0.3f
        drawAxis(canvas, w, top, axis)
        val then = if (sweep && sweepAt != null) sweepLines.firstOrNull() else null
        if (then != null) {
            for (i in 0 until BINS) pastLine[i] = db(then, i)
            drawTrace(canvas, top, pastLine, then.center, then.span)
            src.set(0, 0, BINS, sweepLines.size)
            dst.set(x(then.center - then.span / 2), top + axis, x(then.center + then.span / 2), top + axis + sweepLines.size * 4 * density)
            canvas.drawBitmap(sweepBitmap, src, dst, smooth)
        } else if (past) {
            val end = min(tape.pos + 1 + ahead, tape.head)
            pastRows.draw(canvas, smooth, top + axis, rowHeight, end, tape.oldest, tape.head, rate, floorDb, ::x)
            val c = pastRows.line(tape.pos, pastLine)
            if (c != 0.0) drawTrace(canvas, top, pastLine, c, rate)
            val y = top + axis + (end - 1 - tape.pos) * rowHeight
            canvas.drawLine(0f, y, w, y, now)
        } else {
            pastRows.clear()
            if (lineSpan > 0) drawTrace(canvas, top, line, lineCenter, lineSpan)
            drawWaterfall(canvas, top + axis)
        }

        if (sweep) {
            for (g in then?.signals ?: Feeds.sweep.value.signals) if (g.active) canvas.drawRect(x(g.freq - g.width / 2), 0f, max(x(g.freq + g.width / 2), x(g.freq - g.width / 2) + density), top, band)
            return
        }
        marks?.let { return drawMarks(canvas, it, top) }
        canvas.drawRect(x(s.vfo + s.low), 0f, x(s.vfo + s.low + s.width), top, band)
        canvas.drawLine(x(s.vfo), 0f, x(s.vfo), height.toFloat(), tuned)
    }

    private fun drawMarks(canvas: Canvas, marks: List<Mark>, top: Float) {
        val h = height.toFloat()
        for (m in marks) {
            val a = x(m.freq - m.width / 2)
            val b = max(x(m.freq + m.width / 2), a + 2 * density)
            if (b < 0 || a > width) continue
            fun tint(alpha: Int) = m.color and 0xFFFFFF or (alpha shl 24)
            area.shader = null
            area.color = tint(if (m.strong) 0x38 else if (m.dashed) 0x12 else 0x10)
            canvas.drawRect(a, 0f, b, top, area)
            if (m.strong) { area.color = tint(0x18); canvas.drawRect(a, top, b, h, area) }        // the waterfall keeps its colours
            val line = if (m.dashed) broken else edge
            line.color = tint(if (m.strong || m.dashed) 0xD0 else 0x40)
            shape.rewind()
            for (at in floatArrayOf(a, b)) { shape.moveTo(at, 0f); shape.lineTo(at, h) }
            canvas.drawPath(shape, line)
            if (m.center) canvas.drawLine((a + b) / 2, 0f, (a + b) / 2, h, tuned)
            val label = m.label ?: continue
            val half = name.measureText(label) / 2 + 3 * density
            val at = ((a + b) / 2).coerceIn(half, max(half, width - half))
            val base = if (m.dashed) h - 6 * density else 12 * density
            area.color = 0xD0070B12.toInt()
            canvas.drawRect(at - half, base - 10 * density, at + half, base + 3 * density, area)
            name.color = tint(0xFF)
            canvas.drawText(label, at, base, name)
        }
    }

    private fun drawAxis(canvas: Canvas, w: Float, top: Float, axis: Float) {
        for (i in 1 until (RANGE_DB / 10).toInt()) {
            val y = top * (1 - i * 10 / RANGE_DB)
            canvas.drawLine(0f, y, w, y, grid)
        }
        val raw = viewSpan / 5
        val p = 10.0.pow(floor(log10(raw)))
        val step = p * when { raw / p < 2 -> 2; raw / p < 5 -> 5; else -> 10 }
        val decimals = max(1, ceil(6 - log10(step)).toInt())
        var f = ceil((viewCenter - viewSpan / 2) / step) * step
        while (f < viewCenter + viewSpan / 2) {
            val px = x(f)
            canvas.drawLine(px, 0f, px, top, grid)
            val label = String.format(Locale.US, "%.${decimals}f", f / 1e6)
            canvas.drawText(label, px - text.measureText(label) / 2, top + axis - 5 * density, text)
            f += step
        }
    }

    private fun drawTrace(canvas: Canvas, top: Float, line: FloatArray, lineCenter: Double, lineSpan: Double) {
        if (width < 2) return
        if (points.size != 4 * (width - 1)) points = FloatArray(4 * (width - 1))
        val first = lineCenter - lineSpan / 2
        val perBin = lineSpan / BINS
        var py = 0f
        for (i in 0 until width) {                      // strongest bin under each pixel, or interpolation when zoomed in
            val a = (frequency(i.toFloat()) - first) / perBin
            val b = (frequency(i + 1f) - first) / perBin
            val db = if (a < 0 || a >= BINS - 1) -200f else if (b - a >= 1) {
                var m = -200f
                for (k in a.toInt()..min(b.toInt(), BINS - 1)) m = max(m, line[k])
                m
            } else {
                val k = a.toInt()
                line[k] + (line[k + 1] - line[k]) * (a - k).toFloat()
            }
            val y = (top * (1 - (db - floorDb + 8) / RANGE_DB)).coerceIn(0f, top)
            if (i > 0) {
                val k = 4 * (i - 1)
                points[k] = i - 1f; points[k + 1] = py; points[k + 2] = i.toFloat(); points[k + 3] = y
            }
            py = y
        }
        if (marks != null) {                            // filled, fading towards the bottom
            shape.rewind()
            shape.moveTo(0f, top)
            for (k in points.indices step 4) shape.lineTo(points[k], points[k + 1])
            shape.lineTo(width.toFloat(), points[points.size - 1])
            shape.lineTo(width.toFloat(), top)
            shape.close()
            if (gradient == null || areaTop != top) { gradient = LinearGradient(0f, 0f, 0f, top, 0x664FC3F7, 0x084FC3F7, Shader.TileMode.CLAMP); areaTop = top }
            area.color = Color.BLACK
            area.shader = gradient
            canvas.drawPath(shape, area)
        }
        canvas.drawLines(points, trace)
    }

    private fun drawWaterfall(canvas: Canvas, top: Float) {
        val h = (if (sweep) 4 else 1.5f).toFloat() * density       // a sweep takes longer than a line
        var y = top
        for (t in tiles) {
            if (y >= height) break
            src.set(0, ROWS - t.used, BINS, ROWS)
            dst.set(x(t.center - t.span / 2), y, x(t.center + t.span / 2), y + t.used * h)
            canvas.drawBitmap(t.bitmap, src, dst, smooth)
            y += t.used * h
        }
    }

    private companion object {
        const val BINS = Native.BINS
        const val ROWS = 32
        const val SWEEPS = 256
        const val TILES = 40
        const val RANGE_DB = 70f

        val PALETTE = IntArray(256).also { p ->
            val stops = intArrayOf(0xFF05070F.toInt(), 0xFF0B2A6B.toInt(), 0xFF1382B8.toInt(), 0xFF35C98B.toInt(), 0xFFF5E050.toInt(), 0xFFF0502A.toInt(), Color.WHITE)
            for (i in p.indices) {
                val t = i / 255f * (stops.size - 1)
                val k = min(t.toInt(), stops.size - 2)
                val f = t - k
                fun mix(shift: Int): Int {
                    val a = stops[k] shr shift and 255
                    return (a + ((stops[k + 1] shr shift and 255) - a) * f).toInt()
                }
                p[i] = Color.rgb(mix(16), mix(8), mix(0))
            }
        }
    }
}
