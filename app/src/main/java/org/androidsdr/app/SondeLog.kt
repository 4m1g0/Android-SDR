package org.androidsdr.app

import android.annotation.SuppressLint
import android.content.ContentValues
import android.content.Context
import android.database.DatabaseUtils
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import android.util.Log
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.time.Instant
import java.util.Locale
import java.util.concurrent.Callable
import java.util.concurrent.ScheduledThreadPoolExecutor
import java.util.concurrent.TimeUnit
import kotlin.math.abs
import kotlin.math.roundToLong

/** One reading of a sonde. [t]: Unix seconds. SI units as the decoder gives them: m, m/s, °C, %, hPa, V. Null = the sonde did not say. */
data class Sample(
    val t: Double, val lat: Double?, val lon: Double?, val alt: Double?, val climb: Double?, val speed: Double?, val heading: Double?,
    val temp: Double?, val humidity: Double?, val pressure: Double?, val battery: Double?, val sats: Int?, val frame: Long?, val snr: Double?,
)

/** A flight in the log. [mine]: received with this phone; false = downloaded from SondeHub. [demo]: from the demonstration or a recording. */
data class Flight(val serial: String, val type: String, val freq: Double?, val first: Double, val last: Double, val maxAlt: Double?, val samples: Int, val mine: Boolean, val demo: Boolean)

enum class FlightFile(val extension: String, val mime: String) { CSV("csv", "text/csv"), GPX("gpx", "application/gpx+xml"), KML("kml", "application/vnd.google-earth.kml+xml") }

/** Everything the sondes said along their flights, on disk, so that it can be graphed and downloaded after the sonde is gone. */
@SuppressLint("StaticFieldLeak")               // the application context
object SondeLog {
    private const val NAME = "sondes.db"
    private const val MAX_FLIGHTS = 200
    private const val MAX_BYTES = 100_000_000L
    private const val WAIT_S = 3L                       // one transaction for what arrives in this time

    private val _flights = MutableStateFlow<List<Flight>>(emptyList())
    /** Newest first. */
    val flights: StateFlow<List<Flight>> = _flights.asStateFlow()

    /** What one sonde said in one message. */
    private class Heard(val serial: String, val type: String, val freq: Double?, val t: Double?, val at: Double, val seen: Double?, val sample: Sample, val track: JSONArray?, val demo: Boolean)
    private class Last(val t: Double?, val frame: Long?, val seen: Double?, val time: Double)

    private val thread = ScheduledThreadPoolExecutor(1) { Thread(it, "sonde-log").apply { priority = Thread.MIN_PRIORITY + 1 } }
    private lateinit var context: Context
    private var db: LogDb? = null                       // this and what follows: only in [thread]
    private var maxFlights = MAX_FLIGHTS
    private var maxBytes = MAX_BYTES
    private val last = HashMap<String, Last>()
    private val erased = HashSet<String>()              // deleted by the user: the track of the decoder must not bring them back
    private val pending = ArrayList<Heard>()
    private var scheduled = false

    fun init(c: Context) {
        context = c.applicationContext
        post { publish() }
    }

    /** The tests work on a database of their own, so that the limits never touch the flights of the user. Null = the real one again. */
    internal fun use(name: String?, flightLimit: Int = MAX_FLIGHTS, byteLimit: Long = MAX_BYTES) {
        wait {
            flush()
            db?.close()
            db = name?.let { LogDb(context, it) }
            maxFlights = flightLimit
            maxBytes = byteLimit
            last.clear()
            erased.clear()
            publish()
        }
    }

    /** A message of the decoder: the `list` of sondes of `native/core/sonde_tracker.cpp`. It comes about once a second from Radio's thread and must return at once. */
    fun received(list: List<JSONObject>, demo: Boolean) {
        val now = System.currentTimeMillis() / 1000.0
        val heard = list.mapNotNull { s ->
            val serial = s.text("serial") ?: return@mapNotNull null
            val t = s.double("t")
            val sample = Sample(t ?: now, s.double("lat"), s.double("lon"), s.double("alt_m"), s.double("climb"), s.double("speed"), s.double("heading"), s.double("temp"),
                s.double("humidity"), s.double("pressure"), s.double("battery"), s.double("sats")?.toInt(), s.double("frame")?.toLong(), s.double("snr_db"))
            Heard(serial, s.text("type") ?: "", s.double("freq_hz"), t, now, s.double("seen"), sample, s.optJSONArray("track"), demo)
        }
        if (heard.isEmpty()) return
        post {
            for (h in heard) {
                val old = last[h.serial]
                val f = h.sample.frame
                // The list has also the silent sondes: only a new frame or a new time of the sonde is a reading.
                if (old != null && old.t == h.t && old.frame == f && (h.t != null || f != null || old.seen == h.seen)) continue
                var s = h.sample
                // The decoder keeps the time and the position of the last fix: a later frame without one is placed by the time of reception.
                if (old != null && h.t != null && old.t == h.t) s = s.copy(t = old.time + ((h.seen ?: h.at) - (old.seen ?: h.at)).coerceAtLeast(0.001), lat = null, lon = null, alt = null,
                    climb = null, speed = null, heading = null)
                last[h.serial] = Last(h.t, f, h.seen, s.t)
                pending.add(Heard(h.serial, h.type, h.freq, h.t, h.at, h.seen, s, h.track, h.demo))
            }
            if (!scheduled && pending.isNotEmpty()) {
                scheduled = true
                thread.schedule({ safely { flush() } }, WAIT_S, TimeUnit.SECONDS)
            }
        }
    }

    /** Readings downloaded from SondeHub; they never replace the ones received here. */
    fun downloaded(serial: String, type: String, freq: Double?, samples: List<Sample>) {
        if (samples.isEmpty()) return
        val copy = samples.toList()
        post {
            flush()
            change { d ->
                if (demoFlight(d, serial) == true) remove(d, serial)
                val times = ArrayList<Long>()
                val frames = HashMap<Long, Long>()
                d.rawQuery("SELECT t, frame FROM sample WHERE serial = ? AND mine = 1 ORDER BY t", arrayOf(serial)).use { c ->
                    while (c.moveToNext()) {
                        times.add(c.getLong(0))
                        if (!c.isNull(1)) frames[c.getLong(1)] = c.getLong(0)
                    }
                }
                for (s in copy) {
                    val t = ms(s.t)
                    val i = times.binarySearch(t).let { if (it < 0) -it - 1 else it }
                    val same = i < times.size && times[i] - t < 500 || i > 0 && t - times[i - 1] < 500 || s.frame?.let { frames[it] }?.let { abs(it - t) < 120_000 } == true
                    if (!same) insert(d, serial, s, false, SQLiteDatabase.CONFLICT_IGNORE)
                }
                summary(d, serial, type, freq, false)
            }
        }
    }

    /** In order of time. Not from the main thread. */
    fun samples(serial: String): List<Sample> = wait {
        flush()
        database().readableDatabase.rawQuery("SELECT t, lat, lon, alt, climb, speed, heading, temp, humidity, pressure, battery, sats, frame, snr FROM sample WHERE serial = ? ORDER BY t", arrayOf(serial)).use { c ->
            fun n(i: Int) = if (c.isNull(i)) null else c.getDouble(i)
            List(c.count) {
                c.moveToPosition(it)
                Sample(c.getLong(0) / 1000.0, n(1), n(2), n(3), n(4), n(5), n(6), n(7), n(8), n(9), n(10), if (c.isNull(11)) null else c.getInt(11), if (c.isNull(12)) null else c.getLong(12), n(13))
            }
        }
    }

    /** Not from the main thread. */
    fun write(serial: String, format: FlightFile, to: File) {
        val samples = samples(serial)
        val type = _flights.value.find { it.serial == serial }?.type ?: ""
        to.bufferedWriter().use { out ->
            when (format) {
                FlightFile.CSV -> csv(out, samples)
                FlightFile.GPX -> gpx(out, serial, type, samples)
                FlightFile.KML -> kml(out, serial, type, samples)
            }
        }
    }

    fun delete(serial: String) = post {
        flush()
        erased.add(serial)
        change { remove(it, serial) }
    }

    // ---- in [thread]

    private fun safely(what: () -> Unit) {
        try {
            what()
        } catch (e: Exception) {
            Log.w("sdr", "sonde log", e)        // a full disk must not stop the reception
        }
    }

    private fun post(what: () -> Unit) = thread.execute { safely(what) }

    private fun <T> wait(what: () -> T): T = thread.submit(Callable { what() }).get()

    private fun database() = db ?: LogDb(context, NAME).also { db = it }

    private fun change(how: (SQLiteDatabase) -> Unit) {
        val d = database().writableDatabase
        d.beginTransaction()
        try {
            how(d)
            prune(d)
            d.setTransactionSuccessful()
        } finally {
            d.endTransaction()
        }
        publish()
    }

    private fun flush() {
        scheduled = false
        if (pending.isEmpty()) return
        val batch = ArrayList(pending)
        pending.clear()
        change { d ->
            for ((serial, all) in batch.groupBy { it.serial }) {
                var demo = demoFlight(d, serial)
                for (h in all) {
                    // One flight per serial, and nothing invented beside what is real: the demonstration gives way, and never comes in after.
                    if (demo == false && h.demo) continue
                    if (demo == true && !h.demo) {
                        remove(d, serial)
                        demo = null
                    }
                    if (demo == null && serial !in erased) backfill(d, h)
                    demo = h.demo
                    d.delete("sample", "serial = ? AND mine = 0 AND t > ? AND t < ?", arrayOf(serial, "${ms(h.sample.t) - 500}", "${ms(h.sample.t) + 500}"))
                    insert(d, serial, h.sample, true, SQLiteDatabase.CONFLICT_REPLACE)
                }
                val h = all.lastOrNull { it.demo == demo } ?: continue
                summary(d, serial, h.type, all.lastOrNull { it.freq != null }?.freq, h.demo)
            }
        }
    }

    /** What the decoder remembers of the way before: [t, lat, lon, alt], decimated. */
    private fun backfill(d: SQLiteDatabase, h: Heard) {
        val track = h.track ?: return
        for (i in 0 until track.length()) {
            val p = track.optJSONArray(i) ?: continue
            val t = p.optDouble(0)
            val lat = p.optDouble(1)
            val lon = p.optDouble(2)
            if (t.isNaN() || lat.isNaN() || lon.isNaN() || t > h.sample.t - 0.5) continue
            insert(d, h.serial, Sample(t, lat, lon, p.optDouble(3).takeIf { !it.isNaN() }, null, null, null, null, null, null, null, null, null, null), true, SQLiteDatabase.CONFLICT_IGNORE)
        }
    }

    private fun ms(t: Double) = (t * 1000).roundToLong()

    private fun insert(d: SQLiteDatabase, serial: String, s: Sample, mine: Boolean, conflict: Int) {
        d.insertWithOnConflict("sample", null, ContentValues(16).apply {
            put("serial", serial); put("t", ms(s.t)); put("mine", mine); put("lat", s.lat); put("lon", s.lon); put("alt", s.alt); put("climb", s.climb); put("speed", s.speed)
            put("heading", s.heading); put("temp", s.temp); put("humidity", s.humidity); put("pressure", s.pressure); put("battery", s.battery); put("sats", s.sats); put("frame", s.frame); put("snr", s.snr)
        }, conflict)
    }

    private fun demoFlight(d: SQLiteDatabase, serial: String): Boolean? =
        d.rawQuery("SELECT demo FROM flight WHERE serial = ?", arrayOf(serial)).use { if (it.moveToFirst()) it.getInt(0) != 0 else null }

    private fun summary(d: SQLiteDatabase, serial: String, type: String, freq: Double?, demo: Boolean) {
        val now = System.currentTimeMillis()
        d.execSQL("INSERT OR IGNORE INTO flight (serial, type, demo) VALUES (?, ?, ?)", arrayOf<Any>(serial, type, if (demo) 1 else 0))
        d.execSQL("UPDATE flight SET type = CASE WHEN ? = '' THEN type ELSE ? END, freq = COALESCE(?, freq), changed = ?, " +
            "(first, last, maxAlt, samples, mine) = (SELECT MIN(t), MAX(t), MAX(alt), COUNT(*), MAX(mine) FROM sample WHERE serial = ?) WHERE serial = ?",
            arrayOf<Any?>(type, type, freq, now, serial, serial))
        d.execSQL("DELETE FROM flight WHERE serial = ? AND samples = 0", arrayOf<Any>(serial))
    }

    private fun remove(d: SQLiteDatabase, serial: String) {
        d.delete("sample", "serial = ?", arrayOf(serial))
        d.delete("flight", "serial = ?", arrayOf(serial))
    }

    /** The flights that changed longest ago go first. Freed pages are used again, so the file stops growing without a VACUUM. */
    private fun prune(d: SQLiteDatabase) {
        fun pages(what: String) = DatabaseUtils.longForQuery(d, "PRAGMA $what", null)
        while (true) {
            val count = DatabaseUtils.queryNumEntries(d, "flight")
            if (count <= 1 || count <= maxFlights && (pages("page_count") - pages("freelist_count")) * pages("page_size") <= maxBytes) return
            remove(d, DatabaseUtils.stringForQuery(d, "SELECT serial FROM flight ORDER BY changed, last LIMIT 1", null))
        }
    }

    private fun publish() {
        _flights.value = database().readableDatabase.rawQuery("SELECT serial, type, freq, first, last, maxAlt, samples, mine, demo FROM flight ORDER BY last DESC", null).use { c ->
            List(c.count) {
                c.moveToPosition(it)
                Flight(c.getString(0), c.getString(1), if (c.isNull(2)) null else c.getDouble(2), c.getLong(3) / 1000.0, c.getLong(4) / 1000.0, if (c.isNull(5)) null else c.getDouble(5),
                    c.getInt(6), c.getInt(7) != 0, c.getInt(8) != 0)
            }
        }
    }

    // ---- files

    private fun time(s: Sample) = Instant.ofEpochMilli(ms(s.t)).toString()
    private fun num(v: Double?, decimals: Int) = if (v == null || !v.isFinite()) "" else String.format(Locale.US, "%.${decimals}f", v)

    private fun csv(out: Appendable, samples: List<Sample>) {
        out.append("time,latitude_deg,longitude_deg,altitude_m,climb_m_s,speed_m_s,heading_deg,temperature_c,humidity_percent,pressure_hpa,battery_v,satellites,frame,snr_db\n")
        for (s in samples) out.append(listOf(time(s), num(s.lat, 6), num(s.lon, 6), num(s.alt, 1), num(s.climb, 2), num(s.speed, 2), num(s.heading, 1), num(s.temp, 1), num(s.humidity, 1),
            num(s.pressure, 2), num(s.battery, 2), s.sats?.toString() ?: "", s.frame?.toString() ?: "", num(s.snr, 1)).joinToString(",")).append('\n')
    }

    /** Serial and type come off the air. */
    private fun xml(v: String) = v.filter { it >= ' ' && it < '\ud800' }.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("\"", "&quot;")

    private fun gpx(out: Appendable, serial: String, type: String, samples: List<Sample>) {
        out.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<gpx version=\"1.1\" creator=\"AndroidSDR\" xmlns=\"http://www.topografix.com/GPX/1/1\">\n")
        out.append("<trk><name>${xml("$type $serial".trim())}</name><trkseg>\n")
        for (s in samples) {
            if (s.lat == null || s.lon == null) continue
            out.append("<trkpt lat=\"${num(s.lat, 6)}\" lon=\"${num(s.lon, 6)}\">")
            if (s.alt != null) out.append("<ele>${num(s.alt, 1)}</ele>")
            out.append("<time>${time(s)}</time></trkpt>\n")
        }
        out.append("</trkseg></trk>\n</gpx>\n")
    }

    private fun kml(out: Appendable, serial: String, type: String, samples: List<Sample>) {
        val way = samples.filter { it.lat != null && it.lon != null && it.alt != null }
        fun at(s: Sample) = "${num(s.lon, 6)},${num(s.lat, 6)},${num(s.alt, 1)}"
        fun mark(name: String, s: Sample) {
            out.append("<Placemark><name>$name</name><TimeStamp><when>${time(s)}</when></TimeStamp><Point><altitudeMode>absolute</altitudeMode><coordinates>${at(s)}</coordinates></Point></Placemark>\n")
        }
        out.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<kml xmlns=\"http://www.opengis.net/kml/2.2\">\n<Document><name>${xml("$type $serial".trim())}</name>\n")
        if (way.size > 1) {
            out.append("<Placemark><name>${xml(serial)}</name><LineString><altitudeMode>absolute</altitudeMode><coordinates>\n")
            for (s in way) out.append(at(s)).append('\n')
            out.append("</coordinates></LineString></Placemark>\n")
        }
        if (way.isNotEmpty()) {
            mark("Start", way.first())
            // The highest point is a burst only if it came down afterwards.
            val top = way.maxBy { it.alt!! }
            if (top.alt!! - way.last().alt!! > 300) mark("Burst", top)
            mark("Last point", way.last())
        }
        out.append("</Document>\n</kml>\n")
    }
}

private class LogDb(context: Context, name: String) : SQLiteOpenHelper(context, name, null, 1) {
    override fun onCreate(db: SQLiteDatabase) {
        db.execSQL("CREATE TABLE flight (serial TEXT PRIMARY KEY, type TEXT, freq REAL, first INTEGER, last INTEGER, maxAlt REAL, samples INTEGER, mine INTEGER, demo INTEGER, changed INTEGER)")
        db.execSQL("CREATE TABLE sample (serial TEXT, t INTEGER, mine INTEGER, lat REAL, lon REAL, alt REAL, climb REAL, speed REAL, heading REAL, temp REAL, humidity REAL, pressure REAL, " +
            "battery REAL, sats INTEGER, frame INTEGER, snr REAL, PRIMARY KEY (serial, t)) WITHOUT ROWID")
    }

    override fun onUpgrade(db: SQLiteDatabase, oldVersion: Int, newVersion: Int) = Unit
}
