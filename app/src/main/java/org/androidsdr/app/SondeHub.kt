package org.androidsdr.app

import android.annotation.SuppressLint
import android.content.Context
import android.os.SystemClock
import android.util.Log
import androidx.core.content.edit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.text.SimpleDateFormat
import java.time.Instant
import java.util.Date
import java.util.Locale
import java.util.TimeZone
import java.util.zip.GZIPInputStream
import java.util.zip.GZIPOutputStream
import kotlin.math.abs
import kotlin.math.asin
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt

/** What the user chose. Both ways are off until they are switched on. [callsign]: the name SondeHub shows for this station. */
data class HubSettings(val show: Boolean = false, val upload: Boolean = false, val callsign: String = "", val sharePosition: Boolean = false, val radiusKm: Int = 300)

/** [targets]: the sondes others receive, as [Feeds.map] gives them (same keys in the json: serial, type, alt_m, climb...), with `"hub": true`. Times in Unix ms. */
data class HubState(val settings: HubSettings = HubSettings(), val targets: List<Target> = emptyList(), val fetched: Long? = null, val uploaded: Int = 0, val busy: Boolean = false, val error: String? = null)

class HubReply(val code: Int, val body: String)

/** Optional exchange with https://sondehub.org. */
@SuppressLint("StaticFieldLeak")               // the application context
object SondeHub {
    private const val API = "https://api.v2.sondehub.org"
    private const val POLL_MS = 120_000L                // the service asks not to be polled
    private const val POLL_MAX_MS = 1_800_000L
    private const val REFRESH_MS = 30_000L
    private const val BATCH_MS = 15_000L
    private const val TRIES = 4                         // of a batch, then it is dropped
    private const val UNKNOWN_MS = 3_600_000L           // after SondeHub says that it does not take readings of this application
    private const val QUEUE = 2000
    private const val HOUR_S = 3600.0
    private const val MAX_SAMPLES = 5000
    private const val MAX_REPLY = 40_000_000
    private const val GPS_LEAP_S = 18                   // GPS time is ahead of UTC

    private val _state = MutableStateFlow(HubState())
    val state: StateFlow<HubState> = _state.asStateFlow()

    /** How it talks to the network: method, address, headers, body. The tests put their own here; no test may reach the real service. */
    @Volatile internal var http: (String, String, Map<String, String>, ByteArray?) -> HubReply = ::connect

    // For the tests: the time of the waits, the receiver's place and what it hears itself.
    @Volatile internal var clock: () -> Long = SystemClock::elapsedRealtime
    @Volatile internal var home: () -> Pair<Double, Double>? = { Feeds.home.value }
    @Volatile internal var heard: () -> Set<String> = { Feeds.map(AppId.SONDE).value.targets.map { it.id }.toSet() }

    private lateinit var context: Context
    private val prefs by lazy { context.getSharedPreferences("sondehub", Context.MODE_PRIVATE) }
    private val wake = Channel<Unit>(Channel.CONFLATED)

    // ---- guarded by `this`
    private var watched = false
    private var asked: Long? = null                     // when, by [clock]
    private var interval = POLL_MS
    private var forced = false
    private val queue = ArrayDeque<JSONObject>()
    private val sent = HashMap<String, Double>()        // serial -> the sonde's time of the last reading queued
    private var batch: List<JSONObject> = emptyList()   // being uploaded, or to be tried again
    private var tries = 0
    private var due: Long? = null                       // of the next upload
    private var unknown: Long? = null                   // when SondeHub last refused the application

    fun init(c: Context) {
        val first = !::context.isInitialized
        context = c.applicationContext
        val s = HubSettings(prefs.getBoolean("show", false), prefs.getBoolean("upload", false), prefs.getString("callsign", "")!!, prefs.getBoolean("share_position", false),
            prefs.getInt("radius_km", 300))
        _state.update { it.copy(settings = s) }
        if (first) CoroutineScope(SupervisorJob() + Dispatchers.IO).launch {
            while (true) {
                // Asleep for good while there is nothing to wait for.
                if (idle()) wake.receive() else withTimeoutOrNull(500) { wake.receive() }
                runCatching { poll() }.onFailure { fail(R.string.hub_error_reply, it) }
                runCatching { upload() }.onFailure { fail(R.string.hub_error_reply, it) }
            }
        }
    }

    fun set(change: (HubSettings) -> HubSettings) {
        synchronized(this) {
            val old = _state.value.settings
            val s = change(old).let { it.copy(callsign = it.callsign.trim().take(40), radiusKm = it.radiusKm.coerceIn(1, 2000)) }
            _state.update {
                it.copy(settings = s, error = null, targets = if (s.show && s.radiusKm == old.radiusKm) it.targets else emptyList(), fetched = if (s.show) it.fetched else null)
            }
            if (s.radiusKm != old.radiusKm) forced = true
            unknown = null
            if (!s.upload || s.callsign.isEmpty()) {
                queue.clear()
                sent.clear()
                batch = emptyList()
                due = null
            }
            prefs.edit {
                putBoolean("show", s.show); putBoolean("upload", s.upload); putString("callsign", s.callsign); putBoolean("share_position", s.sharePosition); putInt("radius_km", s.radiusKm)
            }
        }
        wake.trySend(Unit)
    }

    /** The sonde screen is on the screen or not: nothing is asked for when nobody looks. */
    fun watching(on: Boolean) {
        synchronized(this) { watched = on }
        wake.trySend(Unit)
    }

    /** Asks now, if the last time was long enough ago. */
    fun refresh() {
        synchronized(this) { forced = true }
        wake.trySend(Unit)
    }

    /** As new: nothing asked, nothing waiting. For the tests. */
    internal fun reset() {
        synchronized(this) {
            asked = null
            interval = POLL_MS
            forced = false
            watched = false
            queue.clear()
            sent.clear()
            batch = emptyList()
            due = null
            unknown = null
            _state.update { HubState(it.settings) }
        }
    }

    @Synchronized private fun idle() = !(watched && _state.value.settings.show) && queue.isEmpty() && batch.isEmpty()

    // ---- what others receive

    private fun poll() {
        val s = _state.value.settings
        synchronized(this) {
            val now = clock()
            val since = asked?.let { now - it }
            // A refresh may come sooner than the next turn, but never sooner than it is allowed, nor while the service says to wait.
            val wanted = since == null || since >= interval || forced && since >= REFRESH_MS && interval == POLL_MS
            forced = false
            if (!s.show || !watched || !wanted) return
        }
        val here = home() ?: return _state.update { it.copy(error = context.getString(R.string.hub_error_no_position)) }
        synchronized(this) { asked = clock() }
        _state.update { it.copy(busy = true) }
        try {
            // Half a degree of a grid, not the receiver's place; that may move the centre some 40 km, so more is asked for and cut here.
            fun coarse(v: Double) = String.format(Locale.US, "%.1f", (v * 2).roundToInt() / 2.0)
            val url = "$API/sondes?last=3600&lat=${coarse(here.first)}&lon=${coarse(here.second)}&distance=${(s.radiusKm + 40) * 1000}"
            val r = request("GET", url, mapOf("User-Agent" to agent()), null)
            if (r.code != 200) {
                synchronized(this) { if (r.code == 429 || r.code >= 500 || r.code <= 0) interval = min(interval * 2, POLL_MAX_MS) }
                return _state.update { it.copy(error = problem(r.code)) }
            }
            val targets = targets(JSONObject(r.body), here, s.radiusKm)
            synchronized(this) {
                interval = POLL_MS
                if (_state.value.settings.show) _state.update { it.copy(targets = targets, fetched = System.currentTimeMillis(), error = null) }
            }
        } finally {
            _state.update { it.copy(busy = false) }
        }
    }

    private fun targets(reply: JSONObject, here: Pair<Double, Double>, radiusKm: Int): List<Target> {
        val mine = heard()
        val now = System.currentTimeMillis() / 1000.0
        return reply.keys().asSequence().mapNotNull { key ->
            val h = reply.optJSONObject(key) ?: return@mapNotNull null
            val type = type(h) ?: return@mapNotNull null
            val serial = local(type, h.text("serial") ?: key)
            val lat = h.double("lat") ?: return@mapNotNull null
            val lon = h.double("lon") ?: return@mapNotNull null
            val t = time(h) ?: return@mapNotNull null
            val distance = distanceKm(here.first, here.second, lat, lon)
            if (serial in mine || now - t > HOUR_S || distance > radiusKm) return@mapNotNull null
            val j = JSONObject().put("serial", serial).put("type", type).put("subtype", h.text("subtype") ?: type).put("hub", true).put("lat", lat).put("lon", lon)
                .put("t", t).put("age", max(0.0, now - t)).put("distance_km", (distance * 10).roundToInt() / 10.0).put("bearing", bearing(here.first, here.second, lat, lon).roundToInt())
            (h.double("frequency") ?: h.double("tx_frequency"))?.let { j.put("freq_hz", (it * 1e6).roundToInt()) }
            for ((from, to) in listOf("alt" to "alt_m", "vel_v" to "climb", "vel_h" to "speed", "heading" to "heading", "temp" to "temp", "humidity" to "humidity", "pressure" to "pressure",
                "batt" to "battery", "sats" to "sats", "frame" to "frame")) h.double(from)?.takeIf { it.isFinite() }?.let { j.put(to, it) }
            h.text("uploader_callsign")?.let { j.put("uploader", it) }
            Target(serial, serial, lat, lon, h.double("heading"), j, emptyList())
        }.distinctBy { it.id }.sortedBy { it.json.optDouble("distance_km") }.toList()
    }

    /** The type as our decoder names it. */
    private fun type(h: JSONObject) = h.text("type")?.let { if (it.startsWith("iMet")) "iMet" else it }

    /** SondeHub has the number of the label; our decoder puts the model before it. */
    private fun local(type: String, serial: String) = if (type in PREFIXED && !serial.startsWith("$type-")) "$type-$serial" else serial
    private fun remote(serial: String) = PREFIXED.firstOrNull { serial.startsWith("$it-") }?.let { serial.removePrefix("$it-") } ?: serial
    private val PREFIXED = listOf("DFM", "M10", "M20")

    private fun time(h: JSONObject): Double? {
        val t = h.text("datetime")?.let { runCatching { Instant.parse(it).toEpochMilli() / 1000.0 }.getOrNull() } ?: return null
        return if (h.text("ref_datetime") == "GPS") t - GPS_LEAP_S else t
    }

    private fun distanceKm(la1: Double, lo1: Double, la2: Double, lo2: Double): Double {
        val p = Math.toRadians(la2 - la1) / 2
        val l = Math.toRadians(lo2 - lo1) / 2
        val a = sin(p) * sin(p) + cos(Math.toRadians(la1)) * cos(Math.toRadians(la2)) * sin(l) * sin(l)
        return 2 * 6371 * asin(sqrt(min(1.0, a)))
    }

    private fun bearing(la1: Double, lo1: Double, la2: Double, lo2: Double): Double {
        val a = Math.toRadians(la1)
        val b = Math.toRadians(la2)
        val l = Math.toRadians(lo2 - lo1)
        return (Math.toDegrees(atan2(sin(l) * cos(b), cos(a) * sin(b) - sin(a) * cos(b) * cos(l))) + 360) % 360
    }

    // ---- what this station receives

    /** The same messages as [SondeLog.received]. What comes from a [demo] or a recording is never uploaded. */
    fun received(list: List<JSONObject>, demo: Boolean) {
        val s = _state.value.settings
        // Drop from the map of the others what is now heard here.
        if (_state.value.targets.isNotEmpty()) {
            val mine = list.mapNotNull { it.text("serial") }.toSet()
            _state.update { st -> if (st.targets.none { it.id in mine }) st else st.copy(targets = st.targets.filter { it.id !in mine }) }
        }
        if (demo || !s.upload || s.callsign.isEmpty()) return
        val now = System.currentTimeMillis()
        synchronized(this) {
            if (unknown?.let { clock() - it < UNKNOWN_MS } == true) return    // no use in insisting
            for (m in list) {
                val p = payload(m, s, now) ?: continue
                queue.addLast(p)
                if (queue.size > QUEUE) queue.removeFirst()
            }
            if (queue.isNotEmpty() && due == null) due = clock() + BATCH_MS
        }
        wake.trySend(Unit)
    }

    /** What SondeHub is told of one sonde, or null if it must not be told. */
    private fun payload(m: JSONObject, s: HubSettings, now: Long): JSONObject? {
        val serial = m.text("serial") ?: return null
        val t = m.double("t") ?: return null
        if (sent[serial]?.let { t <= it } == true) return null          // the list has also what was said before
        if (m.optBoolean("encrypted") || m.optInt("ecc", 0) == -1) return null
        if (abs(t - now / 1000.0) > 86_400 || (m.double("age") ?: 0.0) > 60) return null
        val sats = m.double("sats")?.toInt()
        if (sats != null && sats < 4) return null
        val lat = m.double("lat") ?: return null
        val lon = m.double("lon") ?: return null
        val alt = m.double("alt_m") ?: return null
        // iMet is left out: it has no serial number, and ours is not the one SondeHub makes for them.
        val (type, maker) = when (m.text("type")) {
            "RS41" -> "RS41" to "Vaisala"
            "DFM" -> "DFM" to "Graw"
            "M10" -> "M10" to "Meteomodem"
            "M20" -> "M20" to "Meteomodem"
            else -> return null
        }
        val number = remote(serial)
        if (type == "DFM" && !(number.length >= 5 && number.all { it in '0'..'9' })) return null
        val frame = (if (type == "RS41") m.double("frame")?.toLong() else t.toLong()) ?: return null
        val j = JSONObject().put("software_name", "AndroidSDR").put("software_version", version()).put("uploader_callsign", s.callsign).put("time_received", iso(now))
            .put("manufacturer", maker).put("type", type).put("serial", number).put("frame", frame).put("datetime", iso((t * 1000).toLong()))
            .put("lat", lat).put("lon", lon).put("alt", alt).put("ref_datetime", "UTC")
        val sub = m.text("subtype")
        when {
            type == "RS41" && sub != null && sub.startsWith("RS41-") -> j.put("subtype", sub)
            type == "DFM" && sub == "PS-15" -> j.put("type", "PS-15").put("subtype", sub)
            type == "DFM" && sub != null && sub != "DFM" -> j.put("subtype", sub.replace("-", ""))
        }
        for ((from, to) in listOf("climb" to "vel_v", "speed" to "vel_h", "heading" to "heading", "temp" to "temp", "humidity" to "humidity", "pressure" to "pressure", "battery" to "batt",
            "snr_db" to "snr")) m.double(from)?.takeIf { it.isFinite() && (it >= 0 || to != "humidity" && to != "pressure") }?.let { j.put(to, it) }
        if (sats != null) j.put("sats", sats)
        m.double("freq_hz")?.takeIf { it > 0 }?.let { j.put("frequency", it / 1e6) }
        m.double("tx_freq_hz")?.let { j.put("tx_frequency", it / 1e6) }
        m.double("burst_timer")?.let { j.put("burst_timer", it.toInt()) }
        m.text("xdata")?.let { j.put("xdata", it) }
        // The height of the receiver is not known: 0, as other stations without one.
        if (s.sharePosition) home()?.let { j.put("uploader_position", JSONArray().put(it.first).put(it.second).put(0)) }
        sent[serial] = t
        return j
    }

    private fun iso(ms: Long) = SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss.SSS'000Z'", Locale.US).apply { timeZone = TimeZone.getTimeZone("UTC") }.format(Date(ms))
    private fun version() = context.packageManager.getPackageInfo(context.packageName, 0).versionName ?: "0"
    private fun agent() = "AndroidSDR-${version()}"

    private fun upload() {
        val send = synchronized(this) {
            val at = due ?: return
            if (clock() < at) return
            if (batch.isEmpty()) {
                batch = queue.toList()
                queue.clear()
                tries = 0
            }
            batch
        }
        val date = SimpleDateFormat("EEE, dd MMM yyyy HH:mm:ss 'GMT'", Locale.US).apply { timeZone = TimeZone.getTimeZone("GMT") }.format(Date())
        val body = ByteArrayOutputStream().also { out -> GZIPOutputStream(out).use { it.write(JSONArray(send).toString().toByteArray()) } }.toByteArray()
        val r = request("PUT", "$API/sondes/telemetry",
            mapOf("User-Agent" to agent(), "Content-Type" to "application/json", "Content-Encoding" to "gzip", "Date" to date), body)
        synchronized(this) {
            if (batch !== send) return                  // switched off meanwhile
            val again = (r.code == 429 || r.code >= 500 || r.code <= 0) && ++tries < TRIES
            if (!again) batch = emptyList()
            due = if (batch.isEmpty() && queue.isEmpty()) null else clock() + BATCH_MS
            // 202: taken in part; the reply says which readings were not and why.
            val refused = if (r.code == 202) runCatching { JSONObject(r.body).getJSONArray("errors") }.getOrNull() else null
            val accepted = when (r.code) {
                200 -> send.size
                202 -> max(0, send.size - (refused?.length() ?: send.size))
                else -> 0
            }
            if (r.code == 202 && r.body.contains("software is unknown")) {
                unknown = clock()
                queue.clear()
                due = null
            }
            val error = when {
                r.code == 200 -> null
                r.code == 202 && refused?.length() == 0 -> null
                r.code == 202 && r.body.contains("software is unknown") -> context.getString(R.string.hub_error_unknown_software)
                r.code == 202 -> context.getString(R.string.hub_error_refused, refused?.optJSONObject(0)?.optString("error_message")?.take(200) ?: "")
                else -> problem(r.code)
            }
            _state.update { it.copy(uploaded = it.uploaded + accepted, error = error) }
        }
    }

    // ---- a whole flight

    /** Downloads the whole flight of a sonde into [SondeLog]. False if it could not. */
    suspend fun flight(serial: String): Boolean = withContext(Dispatchers.IO) {
        runCatching {
            val r = request("GET", "$API/sonde/${URLEncoder.encode(remote(serial), "UTF-8")}", mapOf("User-Agent" to agent()), null)
            if (r.code != 200) {
                _state.update { it.copy(error = problem(r.code)) }
                return@runCatching false
            }
            val list = JSONArray(r.body)
            var type = ""
            var freq: Double? = null
            val byTime = sortedMapOf<Long, Sample>()            // several stations heard the same second
            for (i in 0 until list.length()) {
                val h = list.optJSONObject(i) ?: continue
                val t = time(h) ?: continue
                type(h)?.let { type = it }
                h.double("frequency")?.let { freq = it * 1e6 }
                byTime[t.toLong()] = Sample(t, h.double("lat"), h.double("lon"), h.double("alt"), h.double("vel_v"), h.double("vel_h"), h.double("heading"), h.double("temp"),
                    h.double("humidity"), h.double("pressure"), h.double("batt"), h.double("sats")?.toInt(), h.double("frame")?.toLong(), h.double("snr"))
            }
            if (byTime.isEmpty()) return@runCatching false
            SondeLog.downloaded(serial, type, freq, thin(byTime.values.toList()))
            true
        }.getOrElse {
            fail(R.string.hub_error_reply, it)
            false
        }
    }

    /** At most [MAX_SAMPLES], evenly, with the last and the highest. */
    private fun thin(all: List<Sample>): List<Sample> {
        if (all.size <= MAX_SAMPLES) return all
        val step = (all.size + MAX_SAMPLES - 3) / (MAX_SAMPLES - 2)
        val top = all.indices.maxBy { all[it].alt ?: -1e9 }
        return all.filterIndexed { i, _ -> i % step == 0 || i == all.lastIndex || i == top }
    }

    // ---- network

    private fun fail(message: Int, e: Throwable) {
        Log.w("sdr", "sondehub", e)
        _state.update { it.copy(error = context.getString(message), busy = false) }
    }

    private fun problem(code: Int) = if (code <= 0) context.getString(R.string.hub_error_network) else context.getString(R.string.hub_error_server, code)

    private fun request(method: String, url: String, headers: Map<String, String>, body: ByteArray?) = try {
        http(method, url, headers, body)
    } catch (e: Exception) {
        Log.w("sdr", "sondehub $method", e)
        HubReply(0, "")
    }

    /** Follows the redirections of https, which the download of a flight needs. */
    private fun connect(method: String, url: String, headers: Map<String, String>, body: ByteArray?): HubReply {
        val c = URL(url).openConnection() as HttpURLConnection
        try {
            c.requestMethod = method
            c.connectTimeout = 15_000
            c.readTimeout = 15_000
            c.instanceFollowRedirects = true
            for ((k, v) in headers) c.setRequestProperty(k, v)
            c.setRequestProperty("Accept-Encoding", "gzip")
            if (body != null) {
                c.doOutput = true
                c.setFixedLengthStreamingMode(body.size)
                c.outputStream.use { it.write(body) }
            }
            val code = c.responseCode
            val stream = (if (code < 400) c.inputStream else c.errorStream) ?: return HubReply(code, "")
            val buffered = stream.buffered()
            buffered.mark(2)
            val zipped = buffered.read() == 0x1f && buffered.read() == 0x8b     // a stored file may be gzip without saying so
            buffered.reset()
            val out = ByteArrayOutputStream()
            (if (zipped) GZIPInputStream(buffered) else buffered).use {
                val part = ByteArray(65_536)
                while (true) {
                    val n = it.read(part)
                    if (n < 0) break
                    out.write(part, 0, n)
                    check(out.size() <= MAX_REPLY) { "reply too long" }
                }
            }
            return HubReply(code, out.toString("UTF-8"))
        } finally {
            c.disconnect()
        }
    }
}
