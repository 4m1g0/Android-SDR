package org.lizardapps.sdr

import android.annotation.SuppressLint
import android.content.Context
import android.media.AudioManager
import android.media.ToneGenerator
import android.util.AtomicFile
import androidx.annotation.StringRes
import androidx.core.content.edit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.Locale
import java.util.UUID
import java.util.concurrent.Executors
import kotlin.math.abs

/** What the designer is asked: the parameters typed for each type, the others take their defaults. */
data class Design(val type: String = "dipole", val mhz: String = "137.5", val preset: String = "meteor", val all: Map<String, Map<String, String>> = emptyMap(), val z0: Int = 50) {
    val params get() = all[type].orEmpty()
    val hz get() = number(mhz)?.times(1e6) ?: 0.0
    fun lines() = params.entries.joinToString("") { "${it.key}=${it.value}\n" } + "preset=$preset\n"
}

/** An antenna of the user; what is not known is null. Frequencies in MHz, the cable in metres. */
data class Antenna(val id: String = "", val name: String, val type: String = "", val polarisation: String = "vertical", val low: Double, val high: Double, val gain: Double? = null,
    val cable: String = "", val cableLength: Double? = null, val cableLoss: Double? = null, val ampGain: Double? = null, val ampNoise: Double? = null, val notes: String = "",
    val design: Design? = null)

/**
 * [open]: the test on the screen; [run]: the antenna being measured, null = to be chosen; [position]: chosen to be repeated; [wait]: seconds left before measuring.
 * [notice]: why the last thing asked was not done.
 */
data class AntennaState(
    val antennas: List<Antenna> = emptyList(), val tests: List<FieldTest> = emptyList(), val design: Design = Design(), val station: Map<String, String> = emptyMap(),
    val open: String? = null, val run: String? = null, val position: Int? = null, val busy: Boolean = false, val wait: Int? = null,
    val pause: Int = 5, val auto: Boolean = false, @param:StringRes val notice: Int? = null, @param:StringRes val damaged: Int? = null,
) {
    val test get() = tests.find { it.id == open }
    val measured get() = test?.runs?.find { it.id == run }
    /** The position to measure now: a number, [CHECK] or null if the antenna is finished. */
    val next: Int? get() {
        val t = test ?: return null
        val r = measured ?: return null
        return position ?: (0 until t.positions).firstOrNull { it !in r.points } ?: CHECK.takeIf { t.positions > 1 && r.check == null && !r.unchecked }
    }
}

/** The first position again, at the end. */
const val CHECK = -1
val POSITIONS = listOf(1, 4, 8, 12, 16, 24, 36)
val POLARISATIONS = listOf("vertical", "horizontal", "RHCP", "LHCP", "other")

fun number(s: String) = s.trim().replace(',', '.').toDoubleOrNull()?.takeIf { it.isFinite() }

/** Designs, catalogue and field tests of the antennas application, and the measurements. The files have the format of web-sdr. */
@SuppressLint("StaticFieldLeak")               // the application context
object Antennas {
    private const val MOST = 100
    private const val WIDTH = 30_000
    private lateinit var context: Context
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val disk = Executors.newSingleThreadExecutor()
    private val prefs by lazy { context.getSharedPreferences("antennas", Context.MODE_PRIVATE) }
    private val listFile by lazy { File(context.filesDir, "antennas.json") }
    private val testsFile by lazy { File(context.filesDir, "antenna-tests.json") }
    private val tones by lazy { runCatching { ToneGenerator(AudioManager.STREAM_MUSIC, 90) }.getOrNull() }
    private var countdown: Job? = null
    private val peaks = ArrayDeque<Double>()
    private val _state = MutableStateFlow(AntennaState())
    private val _level = MutableStateFlow<JSONObject?>(null)
    val state = _state.asStateFlow()
    /** What the receiver hears, five times a second. */
    val level = _level.asStateFlow()
    val width get() = _state.value.test?.width ?: WIDTH

    fun init(c: Context) {
        context = c
        scope.launch {
            val list = read(listFile, "antennas", ::antenna)
            val tests = read(testsFile, "tests", ::test)
            val design = runCatching { design(JSONObject(prefs.getString("design", null)!!)) }.getOrDefault(Design())
            val station = runCatching { JSONObject(prefs.getString("station", "{}")!!).strings() }.getOrDefault(emptyMap())
            _state.update {
                it.copy(antennas = sorted(list.orEmpty()), tests = tests.orEmpty().sortedByDescending { t -> t.created }, design = design, station = station,
                    pause = prefs.getInt("pause", 5), auto = prefs.getBoolean("auto", false), damaged = R.string.ant_damaged.takeIf { list == null || tests == null })
            }
        }
        scope.launch { Radio.state.collect(::follow) }
    }

    // ---- designer and station

    fun setDesign(d: Design) {
        _state.update { it.copy(design = d) }
        prefs.edit { putString("design", json(d).put("all", JSONObject(d.all.mapValues { JSONObject(it.value) })).toString()) }
    }

    fun setParam(name: String, value: String) = _state.value.design.let { d -> setParams(if (value.isBlank()) d.params - name else d.params + (name to value.trim().replace(',', '.'))) }
    fun setParams(p: Map<String, String>) = _state.value.design.let { d -> setDesign(d.copy(all = d.all + (d.type to p))) }

    fun setStation(values: Map<String, String>) {
        _state.update { it.copy(station = values) }
        prefs.edit { putString("station", JSONObject(values).toString()) }
    }

    // ---- catalogue

    /** Adds it, or replaces the one with its id. */
    fun save(a: Antenna): Boolean {
        val old = _state.value.antennas
        if (a.id.isEmpty() && old.size >= MOST) return false
        val one = if (a.id.isEmpty()) a.copy(id = newId()) else a
        setAntennas(old.filter { it.id != one.id } + one)
        return true
    }

    fun delete(a: Antenna) = setAntennas(_state.value.antennas - a)

    private fun setAntennas(list: List<Antenna>) {
        _state.update { it.copy(antennas = sorted(list)) }
        disk.execute { write(listFile, exported()) }
    }

    fun exported(): String = JSONObject().put("format", "websdr-antennas").put("version", 1).put("antennas", JSONArray(_state.value.antennas.map(::json))).toString(1)

    /** All or nothing. An antenna with a known id is replaced, the others are added. -> how many, or null if it is not a catalogue. */
    fun import(text: String): Int? {
        val list = runCatching { JSONObject(text).getJSONArray("antennas").objects().map(::antenna) }.getOrNull() ?: return null
        val fresh = list.map { if (it.id.isEmpty()) it.copy(id = newId()) else it }.associateBy { it.id }
        val all = _state.value.antennas.filter { it.id !in fresh } + fresh.values
        if (all.size > MOST) return null
        setAntennas(all)
        return fresh.size
    }

    private fun sorted(l: List<Antenna>) = l.sortedBy { it.name.lowercase() }
    private fun newId() = UUID.randomUUID().toString().take(8)

    // ---- field tests

    private fun send(key: String, value: String) { if (Radio.state.value.app == AppId.ANTENNA) Native.set(key, value) }
    fun settings() = listOf("bandwidth_hz" to "$width")

    fun saveTest(t: FieldTest): String {
        val one = if (t.id.isEmpty()) t.copy(id = newId(), created = System.currentTimeMillis()) else t
        _state.update { s -> s.copy(tests = if (s.tests.any { it.id == one.id }) s.tests.map { if (it.id == one.id) one else it } else listOf(one) + s.tests) }
        writeTests()
        if (_state.value.open == one.id) send("bandwidth_hz", "$width")
        return one.id
    }

    fun deleteTest(t: FieldTest) {
        _state.update { it.copy(tests = it.tests.filter { o -> o.id != t.id }) }
        writeTests()
    }

    private fun writeTests() = disk.execute {
        write(testsFile, JSONObject().put("format", "websdr-antenna-tests").put("version", 1).put("tests", JSONArray(_state.value.tests.map(::json))).toString())
    }

    /** Goes on with the antenna left half done. The receiver takes the settings of the test. */
    fun open(id: String) {
        val t = _state.value.tests.find { it.id == id } ?: return
        Radio.tune(t.hz)
        Radio.setGain(t.gain)
        synchronized(peaks) { peaks.clear() }
        _state.update { it.copy(open = id, run = (t.runs.find { r -> r.points.size < t.positions } ?: t.runs.lastOrNull())?.id, position = null, notice = null) }
        send("bandwidth_hz", "$width")
    }

    fun close() {
        cancel()
        _state.update { it.copy(open = null, run = null, position = null, notice = null) }
        send("bandwidth_hz", "$width")
    }

    /** The dial and the gain set the test until it has measurements; from then on, the test sets them. */
    private fun follow(r: RadioState) {
        val s = _state.value
        val t = s.test ?: return
        if (r.app != AppId.ANTENNA || r.vfo == t.hz && r.gain == t.gain) return
        if (r.gain != t.gain) synchronized(peaks) { peaks.clear() }
        if (t.locked || s.busy) {
            if (r.vfo != t.hz) Radio.tune(t.hz)
            if (r.gain != t.gain) Radio.setGain(t.gain)
        } else change { it.copy(hz = r.vfo, gain = r.gain) }
    }

    private fun change(what: (FieldTest) -> FieldTest) {
        _state.update { s -> s.copy(tests = s.tests.map { if (it.id == s.open) what(it) else it }) }
        writeTests()
    }

    private fun changeRun(id: String?, what: (Run) -> Run) = change { t -> t.copy(runs = t.runs.map { if (it.id == id) what(it) else it }) }

    fun addRun(name: String, antenna: String?, reference: Double?) {
        val r = Run(newId(), name, antenna, reference)
        change { it.copy(runs = it.runs + r) }
        choose(r.id)
    }

    fun deleteRun(id: String) {
        if (_state.value.busy) return
        cancel()
        change { t -> t.copy(runs = t.runs.filter { it.id != id }) }
        if (_state.value.run == id) choose(null)
    }

    /** The antenna to measure, or to choose another. */
    fun choose(id: String?) {
        if (_state.value.busy) return
        cancel()
        _state.update { it.copy(run = id, position = null, notice = null) }
    }

    fun repeat(position: Int) {
        if (_state.value.busy) return
        cancel()
        _state.update { it.copy(position = position, notice = null) }
    }

    fun skipCheck() { cancel(); changeRun(_state.value.run) { it.copy(unchecked = true) } }
    fun setPause(seconds: Int) { _state.update { it.copy(pause = seconds) }; prefs.edit { putInt("pause", seconds) } }
    fun setAuto(on: Boolean) { _state.update { it.copy(auto = on) }; prefs.edit { putBoolean("auto", on) } }
    private fun notice(@StringRes text: Int?) = _state.update { it.copy(notice = text) }

    /** The strongest sample of the last seconds goes to about -15 dBFS: room for a better antenna above, and for the 8 bits below. */
    fun setGain() {
        val r = Radio.state.value
        val peak = synchronized(peaks) { peaks.maxOrNull() }
        if (r.phase != Phase.RUNNING || r.gain < 0 || peak == null) return notice(R.string.ant_no_level)
        val want = r.gain - 150 - (10 * peak).toInt()
        Radio.setGain(r.gains.minByOrNull { abs(it - want) } ?: want.coerceIn(0, 490))
        notice(null)
    }

    /** Measures the next position, after the pause that lets the user step away from the antenna. */
    fun measure() {
        val r = Radio.state.value
        notice(when { r.phase != Phase.RUNNING -> R.string.ant_no_receiver; r.gain < 0 -> R.string.ant_auto_gain; else -> null })
        if (_state.value.run { busy || next == null || notice != null }) return
        countdown?.cancel()
        countdown = scope.launch {
            for (k in _state.value.pause downTo 1) {
                _state.update { it.copy(wait = k) }
                if (k <= 3) tones?.startTone(ToneGenerator.TONE_DTMF_5, 90)
                delay(1000)
            }
            val t = _state.value.test
            val now = Radio.state.value
            if (t == null || abs(now.vfo - t.hz) > 1 || now.gain != t.gain) {      // the receiver connected does not reach it
                _state.update { it.copy(wait = null, notice = R.string.ant_not_same) }
                return@launch
            }
            _state.update { it.copy(wait = null, busy = true) }
            tones?.startTone(ToneGenerator.TONE_DTMF_9, 250)
            send("kind", if (t.bursts) "bursts" else "steady")
            send("measure", if (t.bursts) "60" else "2")
        }
    }

    fun cancel() {
        countdown?.cancel()
        if (_state.value.busy) send("measure", "0")
        _state.update { it.copy(wait = null, busy = false) }
    }

    fun message(m: JSONObject) {
        if (m.getString("type") == "level") {
            _level.value = m
            synchronized(peaks) { m.double("peak_dbfs")?.let(peaks::add); while (peaks.size > 25) peaks.removeFirst() }
            return
        }
        val s = _state.value
        val at = s.next
        if (!s.busy || at == null) return
        val p = Level(m.getDouble("db"), m.getDouble("snr_db"), m.getDouble("spread_db"), m.getBoolean("below"), m.getBoolean("clipped"), m.getInt("count"), System.currentTimeMillis())
        changeRun(s.run) { r -> if (at == CHECK) r.copy(check = p) else r.copy(points = r.points + (at to p), check = r.check.takeIf { at != 0 }) }
        _state.update { it.copy(busy = false, position = null, notice = if (p.clipped) R.string.ant_clipped else if (p.below) R.string.ant_below else null) }
        tones?.startTone(if (p.clipped) ToneGenerator.TONE_PROP_NACK else ToneGenerator.TONE_PROP_ACK, 300)
        if (!p.clipped && _state.value.run { auto && next != null }) measure()
    }

    fun stopped() {
        countdown?.cancel()
        _level.value = null
        synchronized(peaks) { peaks.clear() }
        _state.update { it.copy(wait = null, busy = false) }
    }

    // ---- files

    /** Null if it could not be read; then a copy is kept, because the next change overwrites it. */
    private fun <T> read(f: File, key: String, one: (JSONObject) -> T): List<T>? {
        if (!f.exists()) return emptyList()
        return runCatching { JSONObject(String(AtomicFile(f).readFully())).getJSONArray(key).objects().map(one) }
            .onFailure { runCatching { f.copyTo(File(f.path + ".damaged"), true) } }.getOrNull()
    }

    private fun write(file: File, text: String) {
        val f = AtomicFile(file)
        val out = runCatching { f.startWrite() }.getOrNull() ?: return notice(R.string.not_saved)
        runCatching { out.write(text.toByteArray()) }.onSuccess { f.finishWrite(out) }.onFailure { f.failWrite(out); notice(R.string.not_saved) }
    }

    private fun JSONObject.strings() = keys().asSequence().filter { !isNull(it) }.associateWith { get(it).toString() }
    private fun numbers(p: Map<String, String>) = JSONObject(p.mapValues { (_, v) -> v.toDoubleOrNull() ?: v })
    private fun json(d: Design): JSONObject = JSONObject().put("type", d.type).put("freq_hz", d.hz).put("params", numbers(d.params)).put("preset", d.preset).put("z0", d.z0)

    private fun design(o: JSONObject): Design {
        val type = o.getString("type")
        val all = o.optJSONObject("all")?.let { a -> a.keys().asSequence().associateWith { a.getJSONObject(it).strings() } }
        return Design(type, plain(o.getDouble("freq_hz") / 1e6), o.optString("preset"), all ?: mapOf(type to (o.optJSONObject("params") ?: JSONObject()).strings()), o.optInt("z0", 50))
    }

    private fun json(a: Antenna) = JSONObject().put("id", a.id).put("name", a.name).put("type", a.type).put("cable", a.cable).put("notes", a.notes).put("lo_mhz", a.low).put("hi_mhz", a.high)
        .put("polarisation", a.polarisation).putOpt("gain_dbi", a.gain).putOpt("cable_m", a.cableLength).putOpt("cable_loss_db", a.cableLoss).putOpt("lna_gain_db", a.ampGain)
        .putOpt("lna_nf_db", a.ampNoise).putOpt("design", a.design?.let { d -> JSONObject().put("type", d.type).put("freq_hz", d.hz).put("params", numbers(d.params)) })

    private fun antenna(o: JSONObject): Antenna {
        fun within(key: String, low: Double, high: Double) = o.double(key)?.also { require(it in low..high) }
        val a = Antenna(o.optString("id").filter { it.isLetterOrDigit() || it == '-' }.take(40), o.getString("name").trim(), o.optString("type"), o.optString("polarisation", "vertical"),
            o.getDouble("lo_mhz"), o.getDouble("hi_mhz"), within("gain_dbi", -60.0, 60.0), o.optString("cable"), within("cable_m", 0.0, 1000.0), within("cable_loss_db", 0.0, 200.0),
            within("lna_gain_db", 0.0, 80.0), within("lna_nf_db", 0.0, 30.0), o.optString("notes"), if (o.isNull("design")) null else design(o.getJSONObject("design")))
        require(a.name.isNotEmpty() && a.name.length <= 60 && a.notes.length <= 1000 && a.low > 0 && a.low < a.high && a.high <= 10_000 && a.polarisation in POLARISATIONS)
        return a
    }

    private fun json(p: Level) = JSONObject().put("level_db", p.db).put("snr_db", p.snr).put("spread_db", p.spread).put("below", p.below).put("clipped", p.clipped).put("count", p.count)
        .put("t", p.time / 1000.0)
    private fun level(o: JSONObject) = Level(o.getDouble("level_db"), o.getDouble("snr_db"), o.getDouble("spread_db"), o.getBoolean("below"), o.getBoolean("clipped"), o.optInt("count", 1),
        (o.optDouble("t", 0.0) * 1000).toLong())

    private fun json(t: FieldTest) = JSONObject().put("id", t.id).put("name", t.name).put("created", t.created / 1000.0).put("freq_hz", t.hz).put("bw_hz", t.width)
        .put("mode", if (t.bursts) "bursts" else "continuous").put("gain", t.gain / 10.0).putOpt("distance_m", t.distance).put("positions", t.positions).put("method", if (t.turn) "turn" else "walk")
        .put("runs", JSONArray(t.runs.map { r ->
            JSONObject().put("id", r.id).put("name", r.name).putOpt("antenna_id", r.antenna).putOpt("reference_dbi", r.reference).putOpt("check", r.check?.let(::json)).put("unchecked", r.unchecked)
                .put("points", JSONObject().also { o -> for ((i, p) in r.points) o.put("$i", json(p)) })
        }))

    private fun test(o: JSONObject) = FieldTest(o.getString("id"), o.getString("name"), (o.getDouble("created") * 1000).toLong(), o.getDouble("freq_hz"), o.getInt("bw_hz"),
        o.getString("mode") == "bursts", Math.round(o.getDouble("gain") * 10).toInt(), o.double("distance_m"), o.getInt("positions").also { require(it in POSITIONS) }, o.getString("method") == "turn",
        o.getJSONArray("runs").objects().map { r ->
            val points = r.getJSONObject("points")
            Run(r.getString("id"), r.getString("name"), r.text("antenna_id"), r.double("reference_dbi"), points.keys().asSequence().associate { it.toInt() to level(points.getJSONObject(it)) },
                r.optJSONObject("check")?.let(::level), r.optBoolean("unchecked"))
        })
}

/** A number without needless zeros, for a text field. */
fun plain(v: Double): String = String.format(Locale.US, "%.6f", v).trimEnd('0').trimEnd('.')
