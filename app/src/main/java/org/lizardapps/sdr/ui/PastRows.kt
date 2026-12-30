package org.lizardapps.sdr.ui

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.view.View
import org.lizardapps.sdr.Native
import java.util.concurrent.Executors
import kotlin.math.max

/**
 * Waterfall of what was received before, for [view]. The lines are read with [read] (first line, bytes of the lines, centre of each one or 0 if it is not
 * there) in another thread, 32 at a time, and the ones last seen are kept. A byte is [FLOOR] + [STEP] dB each.
 */
class PastRows(private val view: View, private val palette: IntArray, private val rangeDb: Float, private val read: (Long, ByteArray, DoubleArray) -> Unit) {
    private class Tile(val head: Long) {                // head: how much was recorded when it was read
        val rows = ByteArray(ROWS * Native.BINS)
        val centers = DoubleArray(ROWS)                 // 0: not there
        val bitmap: Bitmap = Bitmap.createBitmap(Native.BINS, ROWS, Bitmap.Config.ARGB_8888)
    }

    private val tiles = object : LinkedHashMap<Long, Tile>(32, 0.75f, true) {
        override fun removeEldestEntry(eldest: Map.Entry<Long, Tile>) = size > KEPT
    }
    private val loading = HashSet<Long>()
    private var generation = 0
    @Volatile private var wanted = LongRange.EMPTY
    private val src = Rect()
    private val dst = RectF()

    fun clear() {
        if (tiles.isEmpty() && loading.isEmpty()) return
        tiles.clear()
        loading.clear()
        generation++
    }

    private fun tile(n: Long, head: Long, floorDb: Float): Tile? {
        val t = tiles[n]
        val whole = (n + 1) * ROWS
        if ((t == null || t.head < whole && head > t.head) && loading.add(n)) {
            val now = generation
            READER.execute {
                val fresh = if (n in wanted) Tile(head).also { load(it, n, floorDb) } else null       // the finger has gone on
                view.post {
                    if (now != generation) return@post
                    loading.remove(n)
                    if (fresh != null) tiles[n] = fresh
                    view.invalidate()
                }
            }
        }
        return t
    }

    private fun load(t: Tile, n: Long, floorDb: Float) {
        read(n * ROWS, t.rows, t.centers)
        val colors = IntArray(256) { palette[((FLOOR + it * STEP - floorDb + 4) * (255f / rangeDb)).toInt().coerceIn(0, 255)] }
        val pixels = IntArray(ROWS * Native.BINS)
        for (r in 0 until ROWS) if (t.centers[r] != 0.0) {
            val from = r * Native.BINS
            val to = (ROWS - 1 - r) * Native.BINS       // the newest one on top
            for (i in 0 until Native.BINS) pixels[to + i] = colors[t.rows[from + i].toInt() and 255]
        }
        t.bitmap.setPixels(pixels, 0, Native.BINS, 0, 0, Native.BINS, ROWS)
    }

    /** The line of [slot] in dB; returns the centre of its band, or 0 if it has not been read yet. */
    fun line(slot: Long, out: FloatArray): Double {
        val t = tiles[slot / ROWS] ?: return 0.0
        val r = (slot % ROWS).toInt()
        if (t.centers[r] != 0.0) for (i in out.indices) out[i] = FLOOR + (t.rows[r * Native.BINS + i].toInt() and 255) * STEP
        return t.centers[r]
    }

    /** From [top] down, the slots before [end], each [h] high. [x]: where a frequency is. */
    fun draw(canvas: Canvas, paint: Paint, top: Float, h: Float, end: Long, oldest: Long, head: Long, span: Double, floorDb: Float, x: (Double) -> Float) {
        val last = max(oldest, end - ((view.height - top) / h).toLong() - 1)
        if (end <= last) return
        wanted = last / ROWS - 1..(end - 1) / ROWS + 1
        for (n in (end - 1) / ROWS downTo last / ROWS) {
            val t = tile(n, head, floorDb) ?: continue
            var r = ROWS - 1
            while (r >= 0) {                            // runs of the same band
                val slot = n * ROWS + r
                val c = t.centers[r]
                if (c == 0.0 || slot >= end || slot < oldest) { r--; continue }
                var k = r
                while (k > 0 && t.centers[k - 1] == c && slot - (r - k) - 1 >= oldest) k--
                src.set(0, ROWS - 1 - r, Native.BINS, ROWS - k)
                val y = top + (end - 1 - slot) * h
                dst.set(x(c - span / 2), y, x(c + span / 2), y + (r - k + 1) * h)
                canvas.drawBitmap(t.bitmap, src, dst, paint)
                r = k - 1
            }
        }
    }

    companion object {
        const val ROWS = 32
        private const val KEPT = 40
        const val FLOOR = -140f                         // kRowFloor and kRowStep of rewind.h
        const val STEP = 0.6f
        private val READER = Executors.newSingleThreadExecutor { Thread(it, "past-rows").apply { isDaemon = true } }
    }
}
