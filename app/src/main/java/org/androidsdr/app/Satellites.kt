package org.androidsdr.app

import android.annotation.SuppressLint
import android.content.ContentValues
import android.content.Context
import android.graphics.Bitmap
import android.provider.MediaStore
import android.util.Base64
import android.util.Log
import androidx.annotation.StringRes
import androidx.core.content.edit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.UnknownHostException
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import kotlin.math.abs
import kotlin.math.max

/** [frequency], [mode] and [enabled] are what the user wants; [frequencies] the known ones; [status]: active, events or decommissioned. */
data class Satellite(val number: Int, val name: String, val frequencies: List<Double>, val frequency: Double, val mode: String, val status: String, val enabled: Boolean)
/** [track]: azimuth and elevation. [highest]: when it reaches [top] degrees. */
data class Pass(val satellite: Satellite, val start: Long, val end: Long, val highest: Long, val top: Double, val from: Double, val to: Double, val track: List<Pair<Double, Double>>)
/** Where a satellite is at a moment. Seen from the receiver ([azimuth] to [rate], km and km/s) only if its position is known. */
data class Spot(val number: Int, val time: Long, val lat: Double, val lon: Double, val azimuth: Double = 0.0, val elevation: Double = -90.0, val range: Double = 0.0, val rate: Double = 0.0,
    val altitude: Double = 0.0, val epoch: Long = 0) {
    fun doppler(hz: Double) = -hz * rate / 299_792.458
}
/** The image being received: [rows] lines of [bitmap] are filled. */
data class LiveImage(val id: Int, val bitmap: Bitmap, val rows: Int, val title: String, val version: Int)
/** A saved image; [width] is 0 if nothing else is known about it. */
data class SatImage(val file: File, val title: String, val time: Long, val satellite: String?, val hz: Double, val width: Int, val height: Int, val complete: Boolean, val top: Double?)
data class Problem(@param:StringRes val text: Int, val args: List<Any> = emptyList())
data class SatState(
    val mode: String = "lrpt", val sstvMode: String = "auto", val satellites: List<Satellite> = emptyList(), val minElevation: Int = 10, val auto: Boolean = false, val autoElevation: Int = 25,
    val passes: List<Pass> = emptyList(), val tracks: Map<Int, List<Spot>> = emptyMap(), val orbitsTime: Long = 0, val calculated: Boolean = false, val loading: Boolean = false, val problem: Problem? = null,
    val chosen: Int? = null, val pass: Pass? = null, val path: List<Spot> = emptyList(),     // on the screen; path: of the pass, from ten minutes before to ten after
    val satellite: Satellite? = null,                                                       // tuned, its Doppler is being corrected
    val status: JSONObject? = null, val live: LiveImage? = null, val images: List<SatImage> = emptyList(),
)
/** What changes every second. */
data class SatNow(val time: Long = 0, val spots: List<Spot> = emptyList(), val doppler: Double = 0.0)

/** Orbits, passes and images of the satellite application. The orbits need no receiver. */
@SuppressLint("StaticFieldLeak")               // the application context
object Satellites {
    private const val SOURCE = "https://celestrak.org/NORAD/elements/gp.php?FORMAT=tle&"
    private const val MINUTE = 60_000L
    private const val HOUR = 60 * MINUTE
    private val METEOR = setOf(57166, 59051)            // one request brings both
    val SSTV_MODES = listOf("auto", "Robot36", "Robot72", "MartinM1", "MartinM2", "ScottieS1", "ScottieS2", "PD50", "PD90", "PD120", "PD180")

    private class Refused(val code: Int) : Exception()
    /** What was tuned when an image began. */
    private class Origin(val satellite: String?, val hz: Double, val top: Double?)
    private class Building(val title: String, val channels: Int, val replaces: Int?, val origin: Origin) {
        var bitmap: Bitmap? = null
        var rows = 0
    }

    private lateinit var context: Context
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val wake = Channel<Unit>(Channel.CONFLATED)
    private val disk = Executors.newSingleThreadExecutor()
    private val prefs by lazy { context.getSharedPreferences("sat", Context.MODE_PRIVATE) }
    private val folder by lazy { File(context.filesDir, "sat").apply { mkdirs() } }
    private val orbitsFile by lazy { File(context.filesDir, "orbits.txt") }
    private val building = HashMap<Int, Building>()
    private val saved = HashMap<Int, File>()            // live images already on disk, until their final version arrives
    private val origins = HashMap<Int, Origin>()
    private var version = 0
    @Volatile private var orbits = emptyMap<Int, String>()      // two lines for each satellite
    @Volatile private var dirty = true                          // the passes must be calculated again
    private val _state = MutableStateFlow(SatState())
    private val _now = MutableStateFlow(SatNow())
    val state = _state.asStateFlow()
    val now = _now.asStateFlow()

    fun init(c: Context) {
        context = c
        _state.update { it.copy(mode = prefs.getString("mode", "lrpt")!!, sstvMode = prefs.getString("sstv_mode", "auto")!!, orbitsTime = prefs.getLong("orbits_time", 0),
            minElevation = prefs.getInt("min_elevation", 10), auto = prefs.getBoolean("auto", false), autoElevation = prefs.getInt("auto_elevation", 25)) }
        scope.launch {
            val wanted = JSONObject(prefs.getString("satellites", "{}")!!)
            val list = JSONObject(String(Native.satCatalog())).getJSONArray("satellites").objects().map { s ->
                val own = wanted.optJSONObject(s.getString("catnr")) ?: JSONObject()
                Satellite(s.getInt("catnr"), s.getString("label"), s.getJSONArray("freqs_hz").let { a -> List(a.length()) { a.getDouble(it) } }, own.optDouble("hz", s.getDouble("freq_hz")),
                    own.optString("mode", s.getString("decoder")), s.getString("status"), own.optBoolean("enabled", s.getBoolean("enabled")))
            }
            _state.update { it.copy(satellites = list) }
            if (orbitsFile.exists()) orbits = sets(orbitsFile.readText())
            listImages()
            while (true) {
                val radio = Radio.state.value
                if (radio.app == AppId.SAT && (radio.phase == Phase.RUNNING || _now.subscriptionCount.value > 0)) runCatching { tick(radio) }.onFailure { Log.w("sdr", "orbits", it) }
                withTimeoutOrNull(1000) { wake.receive() }
            }
        }
    }

    private fun again() {
        dirty = true
        wake.trySend(Unit)
    }

    // ---- orbits

    // Without a time of their own: those of version 0.3, that asked for all at once.
    private fun got(s: Satellite) = prefs.getLong("got_${s.number}", if (hasOrbit(s)) prefs.getLong("orbits_time", 0) else 0)
    private fun next(query: String) = prefs.getLong("next_$query", prefs.getLong("asked", 0) + 2 * HOUR)

    /** The requests that bring the orbits of the enabled satellites. */
    private fun queries() = _state.value.satellites.filter { it.enabled }.groupBy { if (it.number in METEOR) "GROUP=weather" else "CATNR=${it.number}" }

    /** Downloads the orbits: by itself, those older than half a day. The server blocks who asks for the same more than once in two hours. */
    fun update(byHand: Boolean = true) {
        if (_state.value.loading) return
        val t = System.currentTimeMillis()
        val wanted = queries().filter { (_, who) -> byHand || who.any { t - got(it) > 12 * HOUR } }
        val ready = wanted.filter { (query, _) -> t >= next(query) }
        if (ready.isEmpty()) {
            if (byHand && wanted.isNotEmpty()) _state.update { it.copy(problem = Problem(R.string.sat_too_soon, listOf(((wanted.keys.minOf(::next) - t) / MINUTE + 1).toInt()))) }
            return
        }
        _state.update { it.copy(loading = true, problem = if (byHand) null else it.problem) }
        scope.launch(Dispatchers.IO) {
            var problem: Problem? = null
            for ((query, who) in ready) {
                prefs.edit { putLong("next_$query", t + 2 * HOUR) }
                try {
                    val new = sets(download(query)).filterKeys { n -> who.any { it.number == n } }
                    keep(new)
                    prefs.edit { for (n in new.keys) putLong("got_$n", t) }
                    who.filter { it.number !in new }.takeIf { it.isNotEmpty() }?.let { m -> problem = Problem(R.string.sat_missing, listOf(m.joinToString { it.name })) }
                } catch (e: Refused) {
                    problem = Problem(R.string.sat_refused, listOf(e.code))
                } catch (e: IOException) {
                    // Without a network it did not get there: if there is nothing to show, it can be tried again soon.
                    if (e is UnknownHostException && who.none(::hasOrbit)) prefs.edit { putLong("next_$query", t + MINUTE) }
                    problem = Problem(R.string.sat_offline)
                    break
                }
            }
            _state.update { it.copy(loading = false, problem = problem) }
        }
    }

    private fun download(query: String): String {
        val c = URL(SOURCE + query).openConnection() as HttpURLConnection
        c.setRequestProperty("User-Agent", "AndroidSDR/0.3")
        c.connectTimeout = 15_000
        c.readTimeout = 15_000
        try {
            if (c.responseCode != 200) throw Refused(c.responseCode)
            return c.inputStream.use { it.readBytes() }.decodeToString()
        } finally {
            c.disconnect()
        }
    }

    /** The orbits of a text with two or three lines for each satellite, without those that are damaged. */
    private fun sets(text: String): Map<Int, String> {
        val lines = text.lines().map { it.trim() }.filter { it.isNotEmpty() }
        val good = spots(lines.joinToString("\n"), null, System.currentTimeMillis()).map { it.number }.toSet()
        return lines.zipWithNext().filter { (a, b) -> a.startsWith("1 ") && b.startsWith("2 ") }.mapNotNull { (a, b) -> a.drop(2).take(5).trim().toIntOrNull()?.let { it to "$a\n$b" } }
            .filter { it.first in good }.toMap()
    }

    @Synchronized private fun keep(new: Map<Int, String>) {
        if (new.isEmpty()) return
        orbits = orbits + new
        orbitsFile.writeText(orbits.values.joinToString("\n"))
        val t = System.currentTimeMillis()
        prefs.edit { putLong("orbits_time", t) }
        _state.update { it.copy(orbitsTime = t) }
        again()
    }

    /** Orbits that the user got elsewhere. */
    fun paste(text: String) {
        scope.launch(Dispatchers.IO) {
            val known = _state.value.satellites.associateBy { it.number }
            val all = sets(text)
            val new = all.filterKeys { it in known }
            keep(new)
            _state.update { it.copy(problem = when {
                new.isNotEmpty() -> Problem(R.string.sat_pasted, listOf(new.keys.joinToString { n -> known.getValue(n).name }))
                all.isNotEmpty() -> Problem(R.string.sat_paste_unknown, listOf(all.keys.joinToString()))
                else -> Problem(R.string.sat_paste_bad)
            }) }
        }
    }

    fun forgetProblem() = _state.update { it.copy(problem = null) }
    fun hasOrbit(s: Satellite) = s.number in orbits

    // ---- positions and passes

    private fun spots(tle: String, home: Pair<Double, Double>?, t: Long): List<Spot> =
        JSONObject(String(Native.satLive(tle, home?.first ?: 0.0, home?.second ?: 0.0, t / 1000.0))).getJSONArray("sats").objects().map { s ->
            val spot = Spot(s.getInt("catnr"), t, s.getDouble("lat"), s.getDouble("lon"), altitude = s.getDouble("alt_km"), epoch = (s.getDouble("epoch") * 1000).toLong())
            if (home == null) spot else spot.copy(azimuth = s.getDouble("az"), elevation = s.getDouble("el"), range = s.getDouble("range_km"), rate = s.getDouble("range_rate"))
        }

    private fun track(number: Int, home: Pair<Double, Double>?, from: Long, to: Long, step: Double): List<Spot> =
        JSONObject(String(Native.satTrack(orbits[number] ?: return emptyList(), number, home?.first ?: 999.0, home?.second ?: 0.0, from / 1000.0, to / 1000.0, step))).getJSONArray("track").let { a ->
            List(a.length()) { i ->
                val p = a.getJSONArray(i)
                val spot = Spot(number, (p.getDouble(0) * 1000).toLong(), p.getDouble(1), p.getDouble(2))
                if (p.length() < 7) spot else spot.copy(azimuth = p.getDouble(3), elevation = p.getDouble(4), range = p.getDouble(5), rate = p.getDouble(6))
            }
        }

    private fun passes(s: SatState, home: Pair<Double, Double>, t: Long): List<Pass> {
        val on = s.satellites.filter { it.enabled }.associateBy { it.number }
        val tle = orbits.filterKeys { it in on }.values.joinToString("\n")
        // From a while ago: one that has already begun keeps its beginning.
        return JSONObject(String(Native.satPasses(tle, home.first, home.second, (t - 20 * MINUTE) / 1000.0, 48.4, s.minElevation.toDouble()))).getJSONArray("passes").objects().map { p ->
            Pass(on.getValue(p.getInt("catnr")), (p.getDouble("aos") * 1000).toLong(), (p.getDouble("los") * 1000).toLong(), (p.getDouble("tca") * 1000).toLong(), p.getDouble("max_el"),
                p.getDouble("aos_az"), p.getDouble("los_az"), p.getJSONArray("track").let { a -> List(a.length()) { a.getJSONArray(it).run { getDouble(1) to getDouble(2) } } })
        }.filter { it.end > t }
    }

    private var lastHome: Pair<Double, Double>? = null
    private var passesTime = 0L
    private var tracksTime = 0L
    private var pathOf: Pass? = null

    private fun tick(radio: RadioState) {
        val t = System.currentTimeMillis()
        val home = Feeds.home.value
        update(byHand = false)
        val all = dirty || home != lastHome || t - passesTime > HOUR / 2 || _state.value.passes.any { it.end < t }
        if (all) {
            dirty = false
            lastHome = home
            passesTime = t
            val list = if (home == null) emptyList() else passes(_state.value, home, t)
            _state.update { s -> s.copy(passes = list, calculated = true, pass = s.pass?.let { old -> list.find { it.satellite.number == s.chosen && abs(it.highest - old.highest) < HOUR / 4 } }
                ?: list.find { it.satellite.number == s.chosen }) }
        }
        val on = _state.value.satellites.filter { it.enabled }.map { it.number }.toSet()
        if (all || t - tracksTime > 20_000) {
            tracksTime = t
            val tracks = on.associateWith { track(it, home, t - 20 * MINUTE, t + 100 * MINUTE, 30.0) }
            _state.update { it.copy(tracks = tracks) }
        }
        val pass = _state.value.pass
        if (pass != pathOf) {
            pathOf = pass
            val path = if (pass == null) emptyList() else track(pass.satellite.number, home, pass.start - 10 * MINUTE, pass.end + 10 * MINUTE, 10.0)
            _state.update { if (it.pass == pass) it.copy(path = path) else it }
        }
        val spots = spots(orbits.filterKeys { it in on || it == _state.value.satellite?.number }.values.joinToString("\n"), home, t)
        val doppler = follow(radio, spots.takeIf { home != null }.orEmpty())
        _now.value = SatNow(t, spots.filter { it.number in on }, doppler)
        if (home != null) automatic(radio, spots, t)
    }

    /** Looks at a satellite: its next pass is shown. Null: at none. */
    fun choose(number: Int?) {
        _state.update { s -> s.copy(chosen = number, pass = s.passes.find { it.satellite.number == number }, path = emptyList()) }
        wake.trySend(Unit)
    }

    fun choose(p: Pass) {
        _state.update { it.copy(chosen = p.satellite.number, pass = p, path = emptyList()) }
        wake.trySend(Unit)
    }

    // ---- settings

    /** Changes a satellite of the list, for ever. */
    fun change(s: Satellite) {
        _state.update { old -> old.copy(satellites = old.satellites.map { if (it.number == s.number) s else it }, chosen = old.chosen.takeIf { it != s.number || s.enabled }) }
        val all = JSONObject()
        for (x in _state.value.satellites) all.put("${x.number}", JSONObject().put("enabled", x.enabled).put("hz", x.frequency).put("mode", x.mode))
        prefs.edit { putString("satellites", all.toString()) }
        again()
    }

    fun setMinElevation(degrees: Int) {
        _state.update { it.copy(minElevation = degrees) }
        prefs.edit { putInt("min_elevation", degrees) }
        again()
    }

    fun setAuto(on: Boolean, degrees: Int = _state.value.autoElevation) {
        _state.update { it.copy(auto = on, autoElevation = degrees) }
        prefs.edit { putBoolean("auto", on); putInt("auto_elevation", degrees) }
    }

    fun setSstvMode(mode: String) {
        _state.update { it.copy(sstvMode = mode) }
        prefs.edit { putString("sstv_mode", mode) }
        send("sstv_mode", mode)
    }

    fun setMode(mode: String) {
        _state.update { it.copy(mode = mode, satellite = it.satellite?.takeIf { s -> s.mode == mode }) }
        prefs.edit { putString("mode", mode) }
        send("mode", mode)
        send("doppler_hz", "0")
    }

    // ---- reception

    private var followed: Int? = null                           // the satellite of [wasUp]
    private var wasUp = false
    private val handled = HashMap<Int, Long>()                  // passes that were tuned without being asked: satellite, highest moment

    /** Tunes a satellite and follows it. */
    fun listen(s: Satellite) {
        _state.update { it.copy(satellite = s) }
        setMode(s.mode)
        Radio.tune(s.frequency)
        wake.trySend(Unit)
    }

    /** Stays on the frequency, without correcting it. */
    fun stopFollowing() {
        _state.update { it.copy(satellite = null) }
        wake.trySend(Unit)
    }

    fun finish() = send("finish", "1")
    fun settings() = listOf("mode" to _state.value.mode, "sstv_mode" to _state.value.sstvMode, "doppler_hz" to "0")
    private fun send(key: String, value: String) { if (Radio.state.value.app == AppId.SAT) Native.set(key, value) }

    /** How much the movement of the tuned satellite shifts its frequency. */
    private fun follow(radio: RadioState, spots: List<Spot>): Double {
        val running = radio.phase == Phase.RUNNING
        val s = _state.value.satellite?.takeIf { !radio.demo || !running }          // a recording of another moment
        val at = spots.find { it.number == s?.number }
        if (followed != at?.number) wasUp = false
        followed = at?.number
        if (at == null) {
            if (_now.value.doppler != 0.0) send("doppler_hz", "0")
            return 0.0
        }
        val doppler = at.doppler(radio.vfo)
        val up = at.elevation > 0
        if (running) send("doppler_hz", String.format(Locale.US, "%.1f", doppler))
        if (running && wasUp && !up) finish()           // it has set: the final versions of the image
        wasUp = up
        return doppler
    }

    /** Tunes the next pass when it begins, unless another satellite is being received. */
    private fun automatic(radio: RadioState, spots: List<Spot>, t: Long) {
        val s = _state.value
        if (!s.auto || radio.phase != Phase.RUNNING || radio.demo) return
        fun Pass.near() = t in start - MINUTE / 2..end - MINUTE / 2
        if (s.satellite != null && (spots.any { it.number == s.satellite.number && it.elevation > 0 } || s.passes.any { it.satellite.number == s.satellite.number && it.near() })) return
        val p = s.passes.filter { it.near() && it.top >= s.autoElevation && abs((handled[it.satellite.number] ?: 0) - it.highest) > HOUR / 2 }
            .minWithOrNull(compareBy({ it.satellite.status != "active" }, { it.start })) ?: return
        handled[p.satellite.number] = p.highest
        listen(p.satellite)
    }

    // ---- images

    fun message(m: JSONObject) {
        val id = m.optInt("id")
        when (m.getString("type")) {
            "state" -> _state.update { it.copy(status = m) }
            "image_start" -> {
                val of = m.optInt("of").takeIf { m.has("of") }
                val s = _state.value
                val t = System.currentTimeMillis()
                val origin = origins[of] ?: Origin(s.satellite?.name, Radio.state.value.vfo, s.passes.find { it.satellite.number == s.satellite?.number && t in it.start..it.end }?.top)
                if (of == null) origins[id] = origin
                building[id] = Building(m.getString("title"), m.getInt("channels"), of, origin)
            }
            "rows" -> building[id]?.let { rows(id, it, m) }
            "image_done" -> {
                val b = building.remove(id) ?: return
                if (!m.getBoolean("discard")) save(id, b, m.getInt("height"), m.getBoolean("complete"))
                if (building.isEmpty()) _state.update { it.copy(live = null) }
            }
        }
    }

    private fun rows(id: Int, b: Building, m: JSONObject) {
        val w = m.getInt("width")
        val y = m.getInt("y")
        val n = m.getInt("count")
        val data = Base64.decode(m.getString("data"), Base64.DEFAULT)
        var bitmap = b.bitmap
        if (bitmap == null || y + n > bitmap.height) {
            val bigger = Bitmap.createBitmap(w, max(y + n, (bitmap?.height ?: 200) * 2), Bitmap.Config.ARGB_8888)
            if (bitmap != null) {
                val old = IntArray(w * b.rows)
                bitmap.getPixels(old, 0, w, 0, 0, w, b.rows)
                bigger.setPixels(old, 0, w, 0, 0, w, b.rows)
            }
            bitmap = bigger
            b.bitmap = bigger
        }
        val px = IntArray(w * n) {
            if (b.channels == 1) (data[it].toInt() and 255) * 0x010101 or (255 shl 24)
            else (255 shl 24) or ((data[3 * it].toInt() and 255) shl 16) or ((data[3 * it + 1].toInt() and 255) shl 8) or (data[3 * it + 2].toInt() and 255)
        }
        bitmap.setPixels(px, 0, w, 0, y, w, n)
        b.rows = max(b.rows, y + n)
        if (b.replaces == null) _state.update { it.copy(live = LiveImage(id, bitmap, b.rows, b.title, ++version)) }
    }

    private fun save(id: Int, b: Building, height: Int, complete: Boolean) {
        val bitmap = b.bitmap ?: return
        val h = height.coerceIn(1, bitmap.height)
        val name = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date()) + "_$id ${b.title.replace(Regex("[^A-Za-z0-9+. -]"), " ")}.png"
        val file = File(folder, name)
        val old = b.replaces?.let(saved::remove)
        if (b.replaces == null) saved[id] = file
        val info = JSONObject().put("title", b.title).put("satellite", b.origin.satellite).put("hz", b.origin.hz).put("top", b.origin.top).put("width", bitmap.width).put("height", h).put("complete", complete)
        disk.execute {
            val part = File(folder, "$name.part")
            if (runCatching {
                    part.outputStream().use { Bitmap.createBitmap(bitmap, 0, 0, bitmap.width, h).compress(Bitmap.CompressFormat.PNG, 100, it) }
                    about(file).writeText(info.toString())
                }.isSuccess && part.renameTo(file)) old?.let(::remove)
            listImages()
        }
    }

    /** The receiver has stopped: what there is of the image is worth keeping. */
    fun stopped() {
        for ((id, b) in building) if (b.replaces == null && b.rows >= 100) save(id, b, b.rows, false)
        building.clear()
        saved.clear()
        origins.clear()
        _state.update { it.copy(status = null, live = null) }
    }

    /** The file with the details of an image. */
    private fun about(f: File) = File(folder, f.name + ".json")
    private fun remove(f: File) { f.delete(); about(f).delete() }

    private fun listImages() {
        val list = folder.listFiles { f -> f.name.endsWith(".png") }.orEmpty().sortedByDescending { it.name }.map { f ->
            val m = runCatching { JSONObject(about(f).readText()) }.getOrDefault(JSONObject())
            SatImage(f, m.text("title") ?: f.name.removeSuffix(".png").substringAfter(' '), f.lastModified(), m.text("satellite"), m.optDouble("hz", 0.0), m.optInt("width"), m.optInt("height"),
                m.optBoolean("complete", true), m.double("top"))
        }
        _state.update { it.copy(images = list) }
    }

    fun delete(i: SatImage) = disk.execute { remove(i.file); listImages() }

    /** Copies an image to the gallery of the phone. */
    fun export(f: File, done: (Boolean) -> Unit) = disk.execute {
        done(runCatching {
            val r = context.contentResolver
            val uri = r.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, ContentValues().apply {
                put(MediaStore.Images.Media.DISPLAY_NAME, f.name)
                put(MediaStore.Images.Media.MIME_TYPE, "image/png")
                put(MediaStore.Images.Media.RELATIVE_PATH, "Pictures/AndroidSDR")
            })!!
            r.openOutputStream(uri)!!.use { o -> f.inputStream().use { it.copyTo(o) } }
        }.isSuccess)
    }
}
