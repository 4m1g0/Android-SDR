package org.androidsdr.app.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.ColorMatrixColorFilter
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Rect
import android.graphics.RectF
import android.util.LruCache
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.View
import org.androidsdr.app.AppId
import org.androidsdr.app.R
import org.androidsdr.app.Target
import java.io.DataInputStream
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import kotlin.math.PI
import kotlin.math.asinh
import kotlin.math.asin
import kotlin.math.atan
import kotlin.math.atan2
import kotlin.math.ceil
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.hypot
import kotlin.math.ln
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.round
import kotlin.math.sin
import kotlin.math.sinh
import kotlin.math.tan

/** OpenStreetMap tiles: memory, disk cache, network. At most two downloads at a time, as their usage policy asks. */
class Tiles(context: Context, private val ready: () -> Unit) {
    private val dir = File(context.cacheDir, "tiles")
    private val memory = object : LruCache<String, Bitmap>(40_000_000) { override fun sizeOf(key: String, value: Bitmap) = value.byteCount }
    private val pending = ConcurrentHashMap.newKeySet<String>()
    private val failed = ConcurrentHashMap<String, Long>()
    private val pool = Executors.newFixedThreadPool(2)
    @Volatile private var wanted = emptySet<String>()   // by the last picture: the rest of the queue is not worth a download
    private var asked = HashSet<String>()

    /** After each picture. */
    fun drawn() {
        wanted = asked
        asked = HashSet()
    }

    /** The tile if it is in memory; otherwise it is requested and [ready] is called later. */
    fun get(z: Int, x: Int, y: Int, request: Boolean = true): Bitmap? {
        val key = "$z/$x/$y"
        if (request) asked.add(key)
        memory.get(key)?.let { return it }
        if (!request || System.currentTimeMillis() - (failed[key] ?: 0) < 30_000 || pending.size > 60 || !pending.add(key)) return null
        pool.execute {
            if (key in wanted) {
                val b = runCatching { load(key) }.getOrNull()
                if (b != null) memory.put(key, b) else failed[key] = System.currentTimeMillis()
            }
            pending.remove(key)
            if (key in wanted) ready()
        }
        return null
    }

    private fun load(key: String): Bitmap? {
        val file = File(dir, "$key.png")
        val fresh = System.currentTimeMillis() - file.lastModified() < 30L * 86_400_000
        if (!file.exists() || !fresh) runCatching {
            val c = URL("https://tile.openstreetmap.org/$key.png").openConnection() as HttpURLConnection
            c.setRequestProperty("User-Agent", "AndroidSDR/0.2 (org.androidsdr.app)")
            c.connectTimeout = 8000
            c.readTimeout = 8000
            try {
                if (c.responseCode == 200) {
                    val part = File(dir, "$key.part").apply { parentFile!!.mkdirs() }
                    c.inputStream.use { i -> part.outputStream().use { i.copyTo(it) } }
                    part.renameTo(file)
                }
            } finally {
                c.disconnect()
            }
        }
        return BitmapFactory.decodeFile(file.path)      // an old one is better than nothing
    }

    fun close() { pool.shutdownNow() }
}

private fun px(lon: Double) = (lon + 180) / 360
private fun py(lat: Double) = 0.5 - asinh(tan(lat.coerceIn(-85.0, 85.0) * PI / 180)) / (2 * PI)

/** A line of (latitude, longitude) points. It may go around the world: it is repeated wherever the map shows it. [width] in dp. */
class MapPath(points: List<Pair<Double, Double>>, val color: Int, val width: Float, val dashed: Boolean = false, val fill: Int = 0) {
    internal val xs = DoubleArray(points.size)          // unit square of the projection, without the jump of the antimeridian
    internal val ys = DoubleArray(points.size)

    init {
        points.forEachIndexed { i, (lat, lon) ->
            val x = px(lon)
            xs[i] = if (i == 0) x else xs[i - 1] + (x - xs[i - 1]).let { it - round(it) }
            ys[i] = py(lat)
        }
    }

    internal val west = xs.minOrNull() ?: 0.0
    internal val east = xs.maxOrNull() ?: 0.0

    companion object {
        /** What is seen from a height, or from where that height is seen: up to the horizon. */
        fun footprint(lat: Double, lon: Double, km: Double, color: Int): MapPath {
            val r = kotlin.math.acos(6371 / (6371 + km))
            val la = lat * PI / 180
            val points = (0..90).map { i ->
                val a = i * 4 * PI / 180
                val b = asin((sin(la) * cos(r) + cos(la) * sin(r) * cos(a)).coerceIn(-1.0, 1.0))
                b * 180 / PI to lon + atan2(sin(a) * sin(r) * cos(la), cos(r) - sin(la) * sin(b)) * 180 / PI
            }
            val pole = kotlin.math.abs(lat) + r * 180 / PI >= 90        // it is not a closed line in this projection
            return MapPath(points, color, 1.5f, fill = if (pole) 0 else color and 0xFFFFFF or 0x20000000)
        }
    }
}

/** A point that is not a [Target]: a satellite if it has an [id], and then it can be selected; otherwise only a small dot with a text. */
class MapMark(val id: String?, val lat: Double, val lon: Double, val color: Int, val name: String)

/** Web Mercator map with targets. Drag, pinch, tap a target; a long press gives the position to [onLongPress]. */
class MapView(context: Context) : View(context) {
    var targets: List<Target> = emptyList()
        set(value) { field = value; if (!placed) fit(); invalidate() }
    var home: Pair<Double, Double>? = null
        set(value) { field = value; if (!placed) fit(); invalidate() }
    var selected: String? = null
        set(value) { field = value; invalidate() }
    var app = AppId.ADSB
    var paths: List<MapPath> = emptyList()
        set(value) { field = value; invalidate() }
    var marks: List<MapMark> = emptyList()
        set(value) { field = value; invalidate() }
    /** The whole Earth: begins with all of it, can go as far away as that, and has no circles around the position. */
    var globe = false
        set(value) { field = value; if (value && !placed) fit() }
    /** Points to look at each time that they change. */
    var focus: List<Pair<Double, Double>>? = null
        set(value) {
            if (field === value) return
            field = value
            unseen = !value.isNullOrEmpty()
            show()
        }
    /** Centre and zoom, to go back to the same place in another view. */
    var camera: DoubleArray?
        get() = if (placed) doubleArrayOf(cx, cy, zoom) else null
        set(value) {
            if (value == null) return
            cx = value[0]
            cy = value[1]
            zoom = value[2]
            placed = true
            unseen = false
            invalidate()
        }
    var onSelect: (String?) -> Unit = {}
    var onLongPress: (Double, Double) -> Unit = { _, _ -> }

    private val density = resources.displayMetrics.density
    private val tiles = Tiles(context) { postInvalidate() }
    private var cx = 0.49                               // centre in the unit square of the projection
    private var cy = 0.38
    private var zoom = 5.0
    private var unseen = false                          // [focus] arrived before the size
    private var placed = false                          // by the user, or once there is something to show

    private val tilePaint = Paint(Paint.FILTER_BITMAP_FLAG).apply {        // dark map: the light inverted, the hues kept
        val k = 0.8f
        val r = -2 * 0.30f * k
        val g = -2 * 0.59f * k
        val b = -2 * 0.11f * k
        colorFilter = ColorMatrixColorFilter(floatArrayOf(k + r, g, b, 0f, 212f, r, k + g, b, 0f, 216f, r, g, k + b, 0f, 224f, 0f, 0f, 0f, 1f, 0f))
    }
    private val icon = Paint(Paint.ANTI_ALIAS_FLAG)
    private val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; color = 0xFF000000.toInt(); strokeWidth = density }
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = 1.5f * density }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFFFFFFF.toInt(); textSize = 11 * density; setShadowLayer(3 * density, 0f, 0f, 0xFF000000.toInt()) }
    private val icons = IconPainter(density)
    private val labels = ArrayList<RectF>()             // drawn in this frame, so that none covers another
    private val labelBack = Paint().apply { color = 0xB00B0F14.toInt() }
    private val path = Path()

    private val coast by lazy {
        DataInputStream(resources.openRawResource(R.raw.coast).buffered()).use { d ->
            val all = ArrayList<MapPath>()
            var part = ArrayList<Pair<Double, Double>>()
            while (d.available() >= 4) {
                val lon = d.readShort()
                val lat = d.readShort()
                if (lon != Short.MAX_VALUE) part.add(lat / 100.0 to lon / 100.0) else { all.add(MapPath(part, 0xFF4A5F7A.toInt(), 1f)); part = ArrayList() }
            }
            all
        }
    }

    private val world get() = 256 * density * 0.75 * 2.0.pow(zoom)          // pixels of the whole map
    private val farthest get() = if (globe && width > 0) (ln(width / (256 * density * 0.75)) / ln(2.0)).coerceIn(0.0, 2.0) else 2.0
    private fun sx(lon: Double) = ((px(lon) - cx) * world + width / 2.0).toFloat()
    private fun sy(lat: Double) = ((py(lat) - cy) * world + height / 2.0).toFloat()

    private val gestures = GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
        override fun onDown(e: MotionEvent) = true

        override fun onSingleTapUp(e: MotionEvent): Boolean {
            val found = targets.filter { it.lat != null && it.lon != null }.map { it.id to hypot(sx(it.lon!!) - e.x, sy(it.lat!!) - e.y) } +
                marks.filter { it.id != null }.map { it.id to hypot(near(it.lon) - e.x, sy(it.lat) - e.y) }
            onSelect(found.filter { it.second < 28 * density }.minByOrNull { it.second }?.first)
            performClick()
            return true
        }

        override fun onDoubleTap(e: MotionEvent): Boolean {
            zoomAt(1.0, e.x, e.y)
            return true
        }

        override fun onLongPress(e: MotionEvent) {
            val (lat, lon) = position(e.x, e.y)
            onLongPress(lat, lon)
        }
    })

    private val drag = Drag(context, gestures) {
        zoomAt(ln(it.scale.toDouble()) / ln(2.0), it.x, it.y)
        move(-it.dx / world, -it.dy / world)
    }

    /** Latitude and longitude under a point of the screen. */
    internal fun position(x: Float, y: Float): Pair<Double, Double> {
        val north = 0.5 - cy - (y - height / 2.0) / world
        return atan(sinh(2 * PI * north)) * 180 / PI to (cx + (x - width / 2.0) / world).mod(1.0) * 360 - 180
    }

    private fun move(dx: Double, dy: Double) {
        cx = (cx + dx).mod(1.0)
        cy += dy
        limit()
        placed = true
        invalidate()
    }

    private fun limit() {
        val room = if (globe) min(0.5, height / 2.0 / world) else 0.0        // no empty strips over the poles
        cy = cy.coerceIn(room, 1 - room)
    }

    /** The nearest copy of a place: [sx] knows only one. */
    private fun near(lon: Double) = ((px(lon) - cx).let { it - round(it) } * world + width / 2.0).toFloat()

    private fun zoomAt(step: Double, x: Float, y: Float) {
        val before = world
        zoom = (zoom + step).coerceIn(farthest, 18.0)
        val k = 1 / before - 1 / world
        move((x - width / 2.0) * k, (y - height / 2.0) * k)
    }

    /** Shows the targets and the own position. */
    fun fit() {
        if (globe) {
            cx = home?.let { px(it.second) } ?: 0.5
            cy = 0.42
            zoom = farthest
            if (width > 0) limit()
            return invalidate()
        }
        val points = targets.mapNotNull { t -> t.lat?.let { it to t.lon!! } } + listOfNotNull(home)
        if (points.isEmpty() || width == 0) return
        val xs = points.map { px(it.second) }
        val ys = points.map { py(it.first) }
        cx = (xs.min() + xs.max()) / 2
        cy = (ys.min() + ys.max()) / 2
        val need = max((xs.max() - xs.min()) / width, (ys.max() - ys.min()) / height) * 1.3
        zoom = if (need > 0) (ln(1 / need / (256 * density * 0.75)) / ln(2.0)).coerceIn(3.0, 11.0) else 8.0
        placed = targets.any { it.lat != null }
        invalidate()
    }

    private fun show() {
        val p = focus
        if (!unseen || p.isNullOrEmpty() || width == 0) return
        unseen = false
        val line = MapPath(p, 0, 0f)
        cx = ((line.west + line.east) / 2).mod(1.0)
        cy = (line.ys.min() + line.ys.max()) / 2
        val need = max((line.east - line.west) / width, (line.ys.max() - line.ys.min()) / height) * 1.3
        zoom = (ln(1 / max(need, 1e-9) / (256 * density * 0.75)) / ln(2.0)).coerceIn(farthest, 7.0)
        placed = true
        limit()
        invalidate()
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        parent.requestDisallowInterceptTouchEvent(true)
        drag.onTouchEvent(event)
        return true
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        if (!placed) fit() else if (globe) {
            zoom = zoom.coerceAtLeast(farthest)
            limit()
        }
        show()
    }

    override fun onDetachedFromWindow() {
        tiles.close()
        super.onDetachedFromWindow()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(0xFF10161F.toInt())
        if (!drawTiles(canvas) && globe) for (p in coast) drawPath(canvas, p)
        tiles.drawn()
        for (p in paths) drawPath(canvas, p)
        home?.let { (la, lo) -> drawHome(canvas, la, lo) }
        for (t in targets) if (t.id != selected) drawTarget(canvas, t)
        val chosen = targets.find { it.id == selected }
        chosen?.let { drawTarget(canvas, it) }
        labels.clear()
        for (m in marks) if (m.id != selected || m.id == null) drawMark(canvas, m)
        val mark = marks.find { it.id != null && it.id == selected }
        mark?.let { drawMark(canvas, it) }
        for (m in listOfNotNull(mark) + marks.filter { it.id != null && it !== mark } + marks.filter { it.id == null }) drawLabel(canvas, m.name, near(m.lon), sy(m.lat))
        chosen?.let { drawLabel(canvas, it) }
        if (zoom > 7 || targets.size < 25) for (t in targets) if (t.id != selected) drawLabel(canvas, t)
        val credit = "© OpenStreetMap contributors"
        canvas.drawText(credit, width - text.measureText(credit) - 6 * density, height - 6 * density, text)
    }

    private val dashes = DashPathEffect(floatArrayOf(6 * density, 5 * density), 0f)

    private fun drawPath(canvas: Canvas, p: MapPath) {
        if (p.xs.size < 2) return
        val scale = world
        val half = width / 2.0 / scale
        for (turn in ceil(cx - half - p.east).toInt()..floor(cx + half - p.west).toInt()) {
            path.reset()
            for (i in p.xs.indices) {
                val x = ((p.xs[i] + turn - cx) * scale + width / 2.0).toFloat()
                val y = ((p.ys[i] - cy) * scale + height / 2.0).toFloat()
                if (i == 0) path.moveTo(x, y) else path.lineTo(x, y)
            }
            if (p.fill != 0) canvas.drawPath(path, icon.apply { color = p.fill })
            line.color = p.color
            line.strokeWidth = p.width * density
            line.pathEffect = if (p.dashed) dashes else null
            canvas.drawPath(path, line)
        }
        line.pathEffect = null
        line.strokeWidth = 1.5f * density
    }

    /** Body and two panels, as big as a finger can hit. */
    private val satellite = Path().apply {
        addRect(-2.5f, -4f, 2.5f, 4f, Path.Direction.CW)
        addRect(-11f, -2.5f, -4f, 2.5f, Path.Direction.CW)
        addRect(4f, -2.5f, 11f, 2.5f, Path.Direction.CW)
        addRect(-4f, -0.7f, 4f, 0.7f, Path.Direction.CW)
    }

    private fun drawMark(canvas: Canvas, m: MapMark) {
        val x = near(m.lon)
        val y = sy(m.lat)
        icon.color = m.color
        if (m.id == null) return canvas.drawCircle(x, y, 3 * density, icon)
        canvas.save()
        canvas.translate(x, y)
        val chosen = m.id == selected
        if (chosen) canvas.drawCircle(0f, 0f, 15 * density, line.apply { color = 0xFFFFFFFF.toInt() })
        canvas.rotate(-35f)
        val k = density * if (chosen) 1.15f else 0.95f
        canvas.scale(k, k)
        edge.strokeWidth = 1.2f
        canvas.drawPath(satellite, edge)
        edge.strokeWidth = density
        canvas.drawPath(satellite, icon)
        canvas.restore()
    }

    /** False if some are missing. */
    private fun drawTiles(canvas: Canvas): Boolean {
        var all = true
        val z = floor(zoom + 0.4).toInt().coerceIn(2, 18)
        val n = 1 shl z
        val size = world / n
        val left = cx * n - width / 2.0 / size
        val top = cy * n - height / 2.0 / size
        val dst = RectF()
        for (ty in floor(top).toInt()..floor(top + height / size).toInt()) {
            if (ty !in 0 until n) continue
            for (tx in floor(left).toInt()..floor(left + width / size).toInt()) {
                dst.set(((tx - left) * size).toFloat(), ((ty - top) * size).toFloat(), ((tx + 1 - left) * size).toFloat(), ((ty + 1 - top) * size).toFloat())
                val x = tx.mod(n)
                val b = tiles.get(z, x, ty)
                if (b != null) canvas.drawBitmap(b, null, dst, tilePaint) else {
                    drawParent(canvas, z, x, ty, dst)
                    all = false
                }
            }
        }
        return all
    }

    /** While a tile arrives: the piece of a coarser one that is already in memory, or the four finer ones. */
    private fun drawParent(canvas: Canvas, z: Int, x: Int, y: Int, dst: RectF) {
        for (up in 1..min(5, z)) {
            val b = tiles.get(z - up, x shr up, y shr up, request = false) ?: continue
            val s = b.width shr up
            val a = (x and (1 shl up) - 1) * s
            val c = (y and (1 shl up) - 1) * s
            canvas.drawBitmap(b, Rect(a, c, a + s, c + s), dst, tilePaint)
            return
        }
        for (k in 0..3) {
            val b = tiles.get(z + 1, 2 * x + k % 2, 2 * y + k / 2, request = false) ?: continue
            val left = if (k % 2 == 0) dst.left else dst.centerX()
            val top = if (k < 2) dst.top else dst.centerY()
            canvas.drawBitmap(b, null, RectF(left, top, left + dst.width() / 2, top + dst.height() / 2), tilePaint)
        }
    }

    private fun drawHome(canvas: Canvas, lat: Double, lon: Double) {
        val x = near(lon)
        val y = sy(lat)
        if (!globe) drawRings(canvas, lat, x, y)
        icon.color = 0xFF4FC3F7.toInt()
        canvas.drawCircle(x, y, 5 * density, icon)
        canvas.drawCircle(x, y, 5 * density, edge)
    }

    private fun drawRings(canvas: Canvas, lat: Double, x: Float, y: Float) {
        line.color = 0x504FC3F7
        val perKm = world / (40075.0 * kotlin.math.cos(lat * PI / 180))
        val km = listOf(1, 2, 5, 10, 20, 50, 100, 200).firstOrNull { it * perKm * 3 > min(width, height) / 2.2 } ?: 200
        for (i in 1..3) {
            val r = (i * km * perKm).toFloat()
            canvas.drawCircle(x, y, r, line)
            canvas.drawText("${i * km} km", x + 3 * density, y - r - 2 * density, text)
        }
    }

    private fun drawTarget(canvas: Canvas, t: Target) {
        val x = sx(t.lon ?: return)
        val y = sy(t.lat ?: return)
        val chosen = t.id == selected
        val others = t.json.optBoolean("hub") || t.json.optBoolean("net")       // received by somebody else: paler, its way dashed
        if (t.trail.size > 1) {
            path.reset()
            t.trail.forEachIndexed { i, (la, lo) -> if (i == 0) path.moveTo(sx(lo), sy(la)) else path.lineTo(sx(lo), sy(la)) }
            line.color = if (chosen) 0xFFFFB74D.toInt() else if (others) 0x60FFB74D else 0x80FFB74D.toInt()
            line.pathEffect = if (others) dashes else null
            canvas.drawPath(path, line)
            line.pathEffect = null
        }
        if (x < -50 || y < -50 || x > width + 50 || y > height + 50) return
        if (!others || chosen) return icons.draw(canvas, x, y, look(app, t), chosen)
        val reach = 24 * density
        canvas.saveLayerAlpha(x - reach, y - reach, x + reach, y + reach, 120)
        icons.draw(canvas, x, y, look(app, t), false)
        canvas.restore()
    }

    private fun drawLabel(canvas: Canvas, t: Target) {
        drawLabel(canvas, t.name, sx(t.lon ?: return), sy(t.lat ?: return))
    }

    private fun drawLabel(canvas: Canvas, name: String, at: Float, y: Float) {
        val x = at + 14 * density
        val box = RectF(x, y - 7 * density, x + text.measureText(name) + 6 * density, y + 7 * density)
        if (box.right < 0 || box.left > width || box.bottom < 0 || box.top > height || labels.any { RectF.intersects(it, box) }) return
        labels.add(box)
        canvas.drawRoundRect(box, 3 * density, 3 * density, labelBack)
        canvas.drawText(name, x + 3 * density, y + 4 * density, text)
    }
}
