package org.lizardapps.sdr

import android.annotation.SuppressLint
import android.content.Context
import android.util.Log
import androidx.core.content.edit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.math.max
import java.util.Locale

fun JSONArray.objects(): List<JSONObject> = List(length()) { getJSONObject(it) }
fun JSONObject.double(key: String): Double? = if (isNull(key)) null else optDouble(key).takeIf { !it.isNaN() }
fun JSONObject.text(key: String): String? = if (isNull(key)) null else optString(key).trim().ifEmpty { null }

data class Suggestion(val app: AppId?, val mode: Mode?, val label: String)
data class Signal(val id: Int, val freq: Double, val width: Double, val snr: Double, val duty: Int, val active: Boolean, val suggestions: List<Suggestion>)
data class SweepState(
    val start: Double = 88e6, val stop: Double = 108e6, val signals: List<Signal> = emptyList(), val total: Int = 0, val seconds: Double = 0.0,
    val done: Int = 0, val steps: Int = 0,
)

/** The transmission being received. */
data class Hit(val freq: Long, val label: String, val mode: String, val snr: Double, val seconds: Double, val open: Boolean)
data class ScanState(
    val presets: Set<ScanPreset> = setOf(ScanPreset.PMR446), val own: List<ScanChannel> = emptyList(), val locked: Set<Long> = emptySet(), val squelch: Int = 9,
    val paused: Boolean = false, val channels: Int = 0, val speed: Double = 0.0, val low: Double = 0.0, val high: Double = 0.0, val hit: Hit? = null,
    val log: List<Recording> = emptyList(),
    /** How long the recordings that are not kept last (0: for ever), and since when that counts (MAX_VALUE: the user has not accepted it yet). */
    val minutes: Int = 60, val since: Long = Long.MAX_VALUE, val bytes: Long = 0, val keptBytes: Long = 0, val bandsOpen: Boolean = false,
)

/** An aircraft or a ship. [json] has everything the decoder knows. */
data class Target(val id: String, val name: String, val lat: Double?, val lon: Double?, val course: Double?, val json: JSONObject, val trail: List<Pair<Double, Double>>)
data class MapState(val targets: List<Target> = emptyList(), val stats: JSONObject = JSONObject())

/** DMR and TETRA: the state of the channel, the texts and the signalling received, newest first, and the carriers of the TETRA network. The calls are in [Calls]. */
data class VoiceEvent(val id: Long, val key: String?, val time: Long, val text: String)
data class VoiceState(val status: JSONObject? = null, val events: List<VoiceEvent> = emptyList(), val messages: List<VoiceEvent> = emptyList(), val carriers: List<Long> = emptyList(), val slot: String = "auto")

/** A received packet, for the applications that are a list of them. [good]: false if it arrived damaged. */
data class Packet(val id: Long, val time: Long, val title: String, val info: String, val details: List<Pair<String, String>>, val good: Boolean, val device: String = "")
/** [devices]: the last reading of each one; [packets]: all of them. */
data class IsmState(val devices: List<Packet> = emptyList(), val packets: List<Packet> = emptyList(), val analyze: Boolean = false, val status: JSONObject? = null)

/** What the applications have received, and their settings. Messages arrive in Radio's control thread. */
@SuppressLint("StaticFieldLeak")               // the application context
object Feeds {
    private lateinit var context: Context
    private val prefs by lazy { context.getSharedPreferences("feeds", Context.MODE_PRIVATE) }
    private var serial = 0L
    private val scanLog by lazy { ScanLog(context) }

    private val _sweep = MutableStateFlow(SweepState())
    private val _scan = MutableStateFlow(ScanState())
    private val maps = mapOf(AppId.ADSB to MutableStateFlow(MapState()), AppId.AIS to MutableStateFlow(MapState()),
        AppId.APRS to MutableStateFlow(MapState()), AppId.SONDE to MutableStateFlow(MapState()))
    private val voices = mapOf(AppId.TETRA to MutableStateFlow(VoiceState()), AppId.DMR to MutableStateFlow(VoiceState()))
    private val _rds = MutableStateFlow<JSONObject?>(null)
    private val _ism = MutableStateFlow(IsmState())
    private val ismKeys = HashMap<String, Long>()
    private val _aprs = MutableStateFlow<List<Packet>>(emptyList())
    private val _home = MutableStateFlow<Pair<Double, Double>?>(null)
    val sweep = _sweep.asStateFlow()
    private val _threshold = MutableStateFlow(8)                // analyzer: dB over the noise to count as a signal
    val threshold = _threshold.asStateFlow()
    val scan = _scan.asStateFlow()
    val home = _home.asStateFlow()
    val rds = _rds.asStateFlow()
    val ism = _ism.asStateFlow()
    val aprs = _aprs.asStateFlow()
    fun map(app: AppId): StateFlow<MapState> = maps.getValue(app)
    fun voice(app: AppId): StateFlow<VoiceState> = voices.getValue(app)

    fun init(c: Context) {
        context = c
        Calls.init(c)
        SondeLog.init(c)
        SondeHub.init(c)
        AprsIs.init(c)
        Legal.init(c)
        _home.value = prefs.getString("home", null)?.split(",")?.mapNotNull { it.toDoubleOrNull() }?.takeIf { it.size == 2 }?.let { it[0] to it[1] }
        _sweep.update { it.copy(start = prefs.getLong("sweep_start", 88_000_000).toDouble(), stop = prefs.getLong("sweep_stop", 108_000_000).toDouble()) }
        _threshold.value = prefs.getInt("sweep_threshold", 8)
        Lora.init(c)
        val own = prefs.getStringSet("own", emptySet())!!.mapNotNull { s ->
            val p = s.split("|", limit = 5)
            runCatching { ScanChannel(p[0].toLong(), p[4], Mode.entries[p[1].toInt()], p[2].toInt(), p[3] == "1") }.getOrNull()
        }.sortedBy { it.freq }
        _scan.value = ScanState(
            presets = prefs.getStringSet("presets", setOf("PMR446"))!!.mapNotNull { n -> ScanPreset.entries.find { it.name == n } }.toSet(), own = own,
            locked = prefs.getStringSet("locked", emptySet())!!.mapNotNull { it.toLongOrNull() }.toSet(), squelch = prefs.getInt("squelch", 9),
            minutes = prefs.getInt("scan_minutes", 60), since = prefs.getLong("scan_since", Long.MAX_VALUE), bandsOpen = prefs.getBoolean("scan_bands", false),
        )
        disk.launch {
            while (true) {                  // the recordings expire with the scanner stopped too
                changeLog()
                delay(15_000)
            }
        }
    }

    /** Commands an application needs before it runs. */
    fun settings(app: AppId): List<Pair<String, String>> = when (app) {
        AppId.SWEEP -> listOf("threshold" to "${_threshold.value}", "range" to _sweep.value.run { "$start,$stop" })
        AppId.SCANNER -> _scan.value.run {
            listOf("dir" to scanLog.dir.path, "open_db" to "$squelch", "close_db" to "${squelch - 3}", "channels" to lines(this), "pause" to if (paused) "1" else "0") +
                locked.map { "lock" to "$it" }
        }
        AppId.ADSB, AppId.AIS, AppId.APRS -> listOf("home" to homeText())
        AppId.SONDE -> listOf("home" to homeText(), "auto" to "1")
        AppId.ISM -> listOf("analyze" to if (_ism.value.analyze) "1" else "0")
        AppId.SAT -> Satellites.settings()
        AppId.TETRA, AppId.DMR -> listOf("calls_dir" to Calls.dir.path, "slot" to voices.getValue(app).value.slot)
        AppId.LORA -> Lora.settings()
        AppId.ANTENNA -> Antennas.settings()
        AppId.FM -> emptyList()
    }

    private fun send(app: AppId, key: String, value: String) { if (Radio.state.value.app == app) Native.set(key, value) }
    private fun homeText() = _home.value?.let { String.format(Locale.US, "%.6f,%.6f", it.first, it.second) } ?: ""

    fun stopped() {
        _scan.update { it.copy(hit = null) }
        _rds.value = null
        for (v in voices.values) v.update { it.copy(status = null) }
        Calls.stopped()
        Lora.stopped()
        Antennas.stopped()
        _ism.update { it.copy(status = null) }
        Satellites.stopped()
    }

    // ---- settings

    fun setRange(start: Double, stop: Double) {
        val radio = Radio.state.value
        val low = max(radio.lowest, 1e6)
        val a = start.coerceIn(low, radio.highest - 1e6)
        val b = stop.coerceIn(a + 200e3, radio.highest)
        _sweep.value = SweepState(a, b)
        prefs.edit { putLong("sweep_start", a.toLong()); putLong("sweep_stop", b.toLong()) }
        send(AppId.SWEEP, "range", "$a,$b")
    }

    fun setThreshold(db: Int) {
        _threshold.value = db
        prefs.edit { putInt("sweep_threshold", db) }
        send(AppId.SWEEP, "threshold", "$db")
    }

    /** The range of the analyzer, if the receiver just connected does not reach it. */
    fun fitRange() = _sweep.value.run { if (stop > Radio.state.value.highest) setRange(start, stop) }

    fun setHome(lat: Double, lon: Double) {
        _home.value = lat to lon
        prefs.edit { putString("home", homeText()) }
        for (a in maps.keys) send(a, "home", homeText())
    }

    fun clearHome() {
        _home.value = null
        prefs.edit { remove("home") }
        for (a in maps.keys) send(a, "home", "")
    }

    fun clearVoice(app: AppId) = voices.getValue(app).update { it.copy(events = emptyList(), messages = emptyList(), carriers = emptyList()) }

    fun setSlot(app: AppId, slot: String) {
        voices.getValue(app).update { it.copy(slot = slot) }
        send(app, "slot", slot)
    }

    fun setAnalyze(on: Boolean) {
        _ism.update { it.copy(analyze = on) }
        send(AppId.ISM, "analyze", if (on) "1" else "0")
    }

    fun clearIsm() = _ism.update { it.copy(devices = emptyList(), packets = emptyList()) }

    private fun lines(s: ScanState): String {
        val own = s.own.map { it.freq }.toSet()         // an own channel replaces the one of a plan
        return (s.own + s.presets.flatMap { it.channels }.filter { it.freq !in own }.distinctBy { it.freq }).joinToString("\n") { it.line() }
    }

    fun togglePreset(p: ScanPreset) = channels { it.copy(presets = if (p in it.presets) it.presets - p else it.presets + p) }
    fun addChannel(c: ScanChannel) = channels { s -> s.copy(own = (s.own.filter { it.freq != c.freq } + c).sortedBy { it.freq }) }
    fun removeChannel(c: ScanChannel) = channels { it.copy(own = it.own - c) }

    private fun channels(change: (ScanState) -> ScanState) {
        _scan.update(change)
        prefs.edit {
            putStringSet("presets", _scan.value.presets.map { it.name }.toSet())
            putStringSet("own", _scan.value.own.map { it.line() + "|" + it.label }.toSet())
        }
        send(AppId.SCANNER, "channels", lines(_scan.value))
    }

    fun setScanSquelch(db: Int) {
        _scan.update { it.copy(squelch = db) }
        prefs.edit { putInt("squelch", db) }
        send(AppId.SCANNER, "open_db", "$db")
        send(AppId.SCANNER, "close_db", "${db - 3}")
    }

    fun setPaused(on: Boolean) {
        _scan.update { it.copy(paused = on, hit = null) }
        send(AppId.SCANNER, "pause", if (on) "1" else "0")
    }

    fun skip() = send(AppId.SCANNER, "skip", "1")

    fun lock(freq: Long) {
        _scan.update { it.copy(locked = it.locked + freq) }
        saveLocked()
        send(AppId.SCANNER, "lock", "$freq")
    }

    fun unlockAll() {
        _scan.update { it.copy(locked = emptySet()) }
        saveLocked()
        send(AppId.SCANNER, "unlock", "all")
    }

    private fun saveLocked() = prefs.edit { putStringSet("locked", _scan.value.locked.map { it.toString() }.toSet()) }

    private val disk = CoroutineScope(SupervisorJob() + Dispatchers.IO.limitedParallelism(1))

    /** The file of the recording being heard: it does not expire meanwhile. */
    @Volatile var scanPlaying: String? = null

    /** The disk is not for the thread that asks (the control one or the main one): one change at a time, in the order asked, and then what has expired goes. */
    private fun changeLog(change: ScanLog.() -> Unit = {}) {
        disk.launch {
            runCatching {
                scanLog.change()
                val s = _scan.value
                scanLog.prune(System.currentTimeMillis(), s.minutes, s.since, scanPlaying)
                val log = scanLog.all()
                var kept = 0L
                var other = 0L
                for (r in log) File(r.path).length().let { if (r.kept) kept += it else other += it }
                _scan.update { it.copy(log = log, bytes = other, keptBytes = kept) }
                if (log.isEmpty()) scanSeen()                               // there is nothing to warn about
            }.onFailure { Log.w("sdr", "scanner recordings", it) }
        }
    }

    fun delete(r: Recording) = changeLog { delete(r) }
    fun keep(r: Recording, on: Boolean) = changeLog { keep(r, on) }
    fun eraseRecordings(keptToo: Boolean) = changeLog { erase(keptToo) }

    fun setScanMinutes(m: Int) {
        _scan.update { it.copy(minutes = m) }
        prefs.edit { putInt("scan_minutes", m) }
        changeLog()
    }

    /**
     * The clock of the expiry starts: the user has said to have read that the recordings made before there was one will go. Until then nothing expires,
     * whoever opens the screen (a test, or the user in a hurry).
     */
    fun scanSeen() {
        if (_scan.value.since != Long.MAX_VALUE) return
        val now = System.currentTimeMillis()
        _scan.update { it.copy(since = now) }
        prefs.edit { putLong("scan_since", now) }
    }

    fun setBandsOpen(open: Boolean) {
        _scan.update { it.copy(bandsOpen = open) }
        prefs.edit { putBoolean("scan_bands", open) }
    }

    // ---- messages

    fun message(app: AppId, m: JSONObject) = when (app) {
        AppId.SWEEP -> sweepMessage(m)
        AppId.SCANNER -> scanMessage(m)
        AppId.ADSB, AppId.AIS, AppId.SONDE -> mapMessage(app, m)
        AppId.APRS -> if (m.getString("type") == "packet") aprsMessage(m) else mapMessage(app, m)
        AppId.ISM -> ismMessage(m)
        AppId.SAT -> Satellites.message(m)
        AppId.TETRA -> {
            if (m.getString("type") == "state") TetraNetworks.recall(m, prefs)
            VoiceText.update(app, m, voices.getValue(app))
        }
        AppId.DMR -> VoiceText.update(app, m, voices.getValue(app))
        AppId.LORA -> Lora.message(m)
        AppId.ANTENNA -> Antennas.message(m)
        AppId.FM -> _rds.value = m
    }

    private fun sweepMessage(m: JSONObject) {
        if (m.getString("type") == "progress") {
            _sweep.update { it.copy(done = m.getInt("done"), steps = m.getInt("steps")) }
            return
        }
        val list = m.getJSONArray("list").objects().map { s ->
            Signal(s.getInt("id"), s.getDouble("freq_hz"), s.getDouble("bw_hz"), s.getDouble("snr_db"), s.getInt("duty"), s.getBoolean("active"),
                s.getJSONArray("suggestions").objects().map { g ->
                    Suggestion(AppId.entries.find { it.name.equals(g.getString("app"), true) }, Mode.entries.find { it.name.equals(g.getString("mode"), true) }, g.getString("label"))
                })
        }
        _sweep.update { it.copy(signals = list.sortedBy { g -> g.freq }, total = m.getInt("total"), seconds = m.getDouble("sweep_s"), done = 0, steps = m.getInt("steps")) }
    }

    private fun label(freq: Long) = _scan.value.run { own.find { it.freq == freq } ?: presets.firstNotNullOfOrNull { p -> p.channels.find { it.freq == freq } } }?.label.orEmpty()

    private fun scanMessage(m: JSONObject) {
        when (m.getString("type")) {
            "scan" -> _scan.update { it.copy(channels = m.getInt("channels"), speed = m.getDouble("windows_per_s"), low = m.optDouble("lo_hz", 0.0), high = m.optDouble("hi_hz", 0.0), hit = null) }
            "tx" -> _scan.update {
                val f = m.getLong("freq_hz")
                it.copy(hit = Hit(f, label(f), m.getString("mode"), m.getDouble("snr_db"), m.getDouble("elapsed"), m.getBoolean("open")))
            }
            "tx_discard" -> _scan.update { it.copy(hit = null) }
            "tx_end" -> {
                val f = m.getLong("freq_hz")
                val r = Recording(0, (m.getDouble("t_start") * 1000).toLong(), f, label(f), m.getString("mode"), m.getDouble("duration_s"), m.getDouble("snr_db"),
                    m.double("ctcss_hz"), m.getString("path"))
                changeLog { add(r) }
                _scan.update { it.copy(hit = null) }
            }
        }
    }

    private fun aprsMessage(m: JSONObject) {
        AprsIs.received(m, Radio.state.value.demo)
        val a = m.optJSONObject("aprs") ?: JSONObject()
        val text = a.optJSONObject("message")?.let { "→ ${it.optString("to")}: ${it.optString("text")}" } ?: a.text("status") ?: a.text("comment") ?: a.text("symbol_name") ?: ""
        val details = listOf("From" to m.optString("src"), "To" to m.optString("dst"), "Path" to m.optString("path"), "Type" to m.optString("ptype"), "Raw" to m.optString("raw"))
        val p = Packet(serial++, (m.getDouble("t") * 1000).toLong(), "${m.optString("src")}  $text", "${m.optString("ptype")}  ${m.double("level_db")?.let { "%.0f dB".format(it) } ?: ""}", details, true)
        _aprs.update { (listOf(p) + it).take(3000) }
    }

    private fun ismMessage(m: JSONObject) {
        val type = m.getString("type")
        if (type == "state") return _ism.update { it.copy(status = m) }
        val known = type == "device"
        val radio = String.format(Locale.US, "%.3f MHz  %s  SNR %.0f dB", m.getDouble("freq_hz") / 1e6, m.optString("mod"), m.optDouble("snr_db", 0.0))
        val p = if (known) {
            val fields = m.getJSONArray("fields").let { a -> List(a.length()) { a.getJSONArray(it).run { getString(0) to getString(1) } } }
            val name = listOfNotNull(m.optString("model"), m.text("id")?.let { "#$it" }, m.text("channel")?.let { "ch $it" }).joinToString(" ")
            Packet(serial++, (m.getDouble("t") * 1000).toLong(), "$name   ${m.optString("summary")}", radio, device = m.getString("key"), good = true, details = listOf("Protocol" to "${m.optInt("protocol")} ${m.optString("name")}") + fields)
        } else {
            val rows = m.getJSONArray("rows").let { a -> List(a.length()) { "Row ${it + 1}" to a.getString(it) } }
            Packet(serial++, (m.getDouble("t") * 1000).toLong(), "? ${m.optString("guess")}  ${m.optInt("pulses")} ⎍  ${m.optDouble("duration_ms", 0.0)} ms", radio, rows, false)
        }
        _ism.update { s ->
            var devices = s.devices
            if (known) {
                val id = ismKeys.getOrPut(m.getString("key")) { -1L - ismKeys.size }
                devices = (listOf(p.copy(id = id)) + devices.filter { it.id != id }).take(300)
            }
            s.copy(devices = devices, packets = (listOf(p) + s.packets).take(3000))
        }
    }

    private fun mapMessage(app: AppId, m: JSONObject) {
        if (app == AppId.AIS) MapExport.heard(m)
        if (!m.has("list")) return
        val state = maps.getValue(app)
        val old = state.value.targets.associateBy { it.id }
        val (key, name) = when (app) { AppId.ADSB -> "hex" to "flight"; AppId.AIS -> "mmsi" to "name"; AppId.APRS -> "call" to "call"; else -> "serial" to "serial" }
        if (app == AppId.SONDE) m.getJSONArray("list").objects().let { l ->
            val demo = Radio.state.value.demo
            SondeLog.received(l, demo)
            SondeHub.received(l, demo)
        }
        val list = m.getJSONArray("list").objects().flatMap { t ->
            val id = t.text(key) ?: "?"
            val at = place(t)
            var trail = old[id]?.trail.orEmpty()
            if (app == AppId.SONDE) trail = t.optJSONArray("track")?.let { a -> List(a.length()) { a.getJSONArray(it).run { getDouble(1) to getDouble(2) } } } ?: trail
            if (at != null && trail.lastOrNull() != at) trail = (trail + at).takeLast(300)
            val course = t.double(when (app) { AppId.ADSB -> "track"; AppId.SONDE -> "heading"; else -> "course" }) ?: t.double("heading")
            // Where a sonde burst and will land: marks of their own, which are not in the list.
            val marks = if (app != AppId.SONDE) emptyList() else listOf("burst" to "✸", "landing" to "▼").mapNotNull { (k, sign) ->
                val p = t.optJSONObject(k) ?: return@mapNotNull null
                val end = place(p) ?: return@mapNotNull null
                Target("$id/$k", "$sign $id", end.first, end.second, null, p.put("mark", k), if (k == "landing" && at != null) listOf(at, end) else emptyList())
            }
            listOf(Target(id, t.text(name) ?: id, at?.first, at?.second, course, t, trail)) + marks
        }
        History.add(app, list, System.currentTimeMillis())
        state.value = MapState(list, (m.optJSONObject("stats") ?: JSONObject()).also { if (m.has("channels")) it.put("channels", m.get("channels")); if (m.has("alerts")) it.put("alerts", m.get("alerts")) })
    }

    private fun place(t: JSONObject) = t.double("lat")?.let { la -> t.double("lon")?.let { lo -> la to lo } }
}
