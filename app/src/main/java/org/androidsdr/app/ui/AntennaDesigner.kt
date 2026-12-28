package org.androidsdr.app.ui

import org.androidsdr.app.number
import java.util.Locale
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.math.MathContext
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sqrt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.androidsdr.app.Antenna
import org.androidsdr.app.AntennaState
import org.androidsdr.app.Antennas
import org.androidsdr.app.Design
import org.androidsdr.app.Native
import org.androidsdr.app.R
import org.androidsdr.app.double
import org.androidsdr.app.objects
import org.androidsdr.app.plain
import org.androidsdr.app.text
import org.json.JSONArray
import org.json.JSONObject

private fun JSONArray.numbers() = List(length()) { optDouble(it, 0.0) }
private fun JSONArray.strings() = List(length()) { getString(it) }
fun megahertz(hz: Double, digits: Int = 5): String = (hz / 1e6).toBigDecimal().round(MathContext(digits)).stripTrailingZeros().toPlainString()
private fun ohms(r: Double, x: Double) = "${fixed(r, 0)} ${if (x < 0) "−" else "+"} j${fixed(abs(x), 0)} Ω"

/** The result of a calculation, a moment after the last change. The one before stays until then. [now]: it is of the present [key]. */
class Calculated(val json: JSONObject?, val now: Boolean)

@Composable
fun calculated(key: Any, work: () -> ByteArray): Calculated {
    val r by produceState<Pair<Any, JSONObject>?>(null, key) {
        if (value != null) delay(250)
        value = key to withContext(Dispatchers.Default) { JSONObject(String(work())) }
    }
    return Calculated(r?.second, r?.first == key)
}

@Composable
fun Designer(info: JSONObject, s: AntennaState, modifier: Modifier) {
    val d = s.design
    val types = remember(info) { info.getJSONArray("types").objects() }
    val presets = remember(info) { info.getJSONArray("presets").objects() }
    val type = types.find { it.getString("id") == d.type } ?: types.first()
    val c = calculated(listOf(d.type, d.mhz, d.preset, d.params)) { Native.antennaDesign(d.type, d.hz, d.lines(), false) }
    val error = c.json?.text("error")
    var good by remember { mutableStateOf<JSONObject?>(null) }          // stays, dimmed, while what is typed is not valid
    if (c.json != null && error == null) good = c.json
    var tuning by remember { mutableStateOf(false) }
    var failed by remember(d) { mutableStateOf<String?>(null) }
    var more by rememberSaveable { mutableStateOf(false) }
    var saving by remember { mutableStateOf<Antenna?>(null) }
    val scope = rememberCoroutineScope()
    fun narrowest(hz: Double) = presets.filter { hz in it.getDouble("lo_hz")..it.getDouble("hi_hz") }.minByOrNull { it.getDouble("hi_hz") - it.getDouble("lo_hz") }?.getString("id").orEmpty()

    FormAndResult(modifier, {
        Wanted(d.mhz) { mhz -> Antennas.setDesign(d.copy(mhz = mhz).let { it.copy(preset = narrowest(it.hz)) }) }
        Text(stringResource(R.string.ant_detail), Modifier.padding(top = 14.dp, bottom = 4.dp), fontSize = 15.sp, fontWeight = FontWeight.Bold)
        Choice(stringResource(R.string.ant_type), type.getString("id"), types.map { t -> t.getString("id") to native(t.getString("title")) + if (t.getString("method") == "estimate") " (${native("estimate")})" else "" }) {
            Antennas.setDesign(d.copy(type = it))
        }
        Choice(stringResource(R.string.ant_band), d.preset, listOf("" to stringResource(R.string.ant_other)) + presets.map { it.getString("id") to native(it.getString("title")) }) { id ->
            val hz = presets.find { it.getString("id") == id }?.getDouble("freq_hz")
            Antennas.setDesign(d.copy(preset = id, mhz = hz?.let { plain(it / 1e6) } ?: d.mhz))
        }
        NumberRow(stringResource(R.string.ant_target), d.mhz, "MHz", low = 1.0, high = 6000.0) { v -> Antennas.setDesign(d.copy(mhz = v).let { it.copy(preset = narrowest(it.hz)) }) }
        FlowRow(Modifier.padding(vertical = 4.dp), Arrangement.spacedBy(8.dp), Arrangement.spacedBy(8.dp)) {
            if (type.getBoolean("tune")) Action(stringResource(if (tuning) R.string.ant_tuning else R.string.ant_tune), enabled = !tuning) {
                tuning = true
                scope.launch {
                    val r = withContext(Dispatchers.Default) { JSONObject(String(Native.antennaDesign(d.type, d.hz, d.lines(), true))) }
                    tuning = false
                    r.text("error")?.let { failed = it }
                    r.optJSONObject("tuned")?.let { t -> Antennas.setParams(d.params + t.keys().asSequence().associateWith { t.get(it).toString() }) }
                }
            }
            if (d.params.isNotEmpty()) Action(stringResource(R.string.ant_defaults), color = Dim) { Antennas.setParams(emptyMap()) }
            Action(stringResource(R.string.ant_parameters) + if (more) " ▴" else " ▾", color = Dim) { more = !more }
        }
        if (more || wide()) Parameters(type.getJSONArray("params").objects(), d, good?.optJSONObject("params")?.takeIf { good?.optString("type") == d.type })
        (failed ?: error)?.let { Note(native(it), BadColor) }
    }) {
        good?.let { r ->
            Column(Modifier.alpha(if (c.now && error == null) 1f else 0.5f), Arrangement.spacedBy(10.dp)) { Result(r, d, presets.find { it.getString("id") == d.preset }) { saving = it } }
        }
    }
    saving?.let { AntennaEditor(it, info) { saving = null } }
}

/** What may be wanted, and the frequency of each in MHz. */
private val WANTED = listOf(R.string.ant_want_fm to "98", R.string.ant_want_planes to "1090", R.string.ant_want_ships to "162", R.string.ant_want_satellites to "137.5", R.string.ant_want_balloons to "403",
    R.string.ant_want_pmr to "446.1", R.string.ant_want_sensors to "433.92", R.string.ant_want_lora to "868.3", R.string.ant_want_aprs to "144.8", R.string.ant_want_tetra to "392")

/** The answer before the engineering: what to receive, and how long to make the arms of a half wave dipole (0.95 of a quarter of the wave). */
@Composable
private fun Wanted(mhz: String, pick: (String) -> Unit) {
    Text(stringResource(R.string.ant_want), Modifier.padding(top = 4.dp), fontSize = 16.sp, fontWeight = FontWeight.Bold)
    val chips = @Composable { ChipRow(Modifier.offset(x = (-12).dp)) { for ((name, f) in WANTED) SmallChip(stringResource(name), number(mhz) == f.toDouble()) { pick(f) } } }
    val answer = @Composable {
        number(mhz)?.takeIf { it in 1.0..6000.0 }?.let { f ->
            val cm = 7130 / f
            val length = String.format(Locale.getDefault(), if (cm < 20) "%.1f" else "%.0f", cm)
            Card(null) {
                Text(stringResource(R.string.ant_length, length), fontSize = 22.sp, fontWeight = FontWeight.Bold, color = Accent)
                Text(stringResource(if (mhz == "137.5") R.string.ant_length_satellite else R.string.ant_length_how, length), fontSize = 13.sp, lineHeight = 18.sp)
            }
        }
    }
    if (wide()) { answer(); chips() } else { chips(); answer() }          // lying down, what is under the chips is not seen
}

/** What does not apply to the choices made is left out. [used]: the values of the last calculation, shown where nothing is typed. */
@Composable
private fun Parameters(fields: List<JSONObject>, d: Design, used: JSONObject?) {
    fun chosen(name: String) = d.params[name] ?: fields.find { it.getString("name") == name }?.getString("default")
    val sheet = chosen("ground") == "metal sheet" || chosen("reflector") == "metal screen"
    for (p in fields) {
        val name = p.getString("name")
        val shown = when (name) {
            "env" -> !sheet
            "height_m" -> !sheet && chosen("env") == "perfect ground"
            "radials", "droop" -> !sheet
            "boom_mm" -> chosen("boom") != "insulated / plastic boom"
            else -> true
        }
        if (!shown) continue
        val label = native(p.getString("label"))
        val help = native(p.getString("help"))
        if (p.getString("kind") == "choice") Choice(label, chosen(name)!!, p.getJSONArray("options").strings().map { it to native(it) }, help) { Antennas.setParam(name, it) }
        else NumberRow(label, d.params[name].orEmpty(), native(p.getString("unit")), used?.text(name) ?: p.text("default") ?: native("auto"), help, p.getDouble("min"), p.getDouble("max")) { Antennas.setParam(name, it) }
    }
}

/** The antenna as it would be kept in the catalogue. */
private fun kept(r: JSONObject, title: String): Antenna {
    val hz = r.getDouble("freq_hz")
    val use = r.optJSONArray("usable_hz")?.numbers() ?: listOf(hz * 0.98, hz * 1.02)
    val own = r.getJSONArray("auto").strings().toSet()
    val params = r.getJSONObject("params").let { p -> p.keys().asSequence().filter { it !in own && !p.isNull(it) }.associateWith { p.get(it).toString() } }
    val pol = r.getString("polarisation").let { p -> when { p.startsWith("right") -> "RHCP"; p.startsWith("left") -> "LHCP"; p.startsWith("vertical") -> "vertical"; p.startsWith("horizontal") -> "horizontal"; else -> "other" } }
    fun round(v: Double, k: Double) = Math.round(v * k) / k
    return Antenna(name = "$title ${megahertz(hz, 4)} MHz".take(60), type = title.take(40), polarisation = pol, low = round(use[0] / 1e6, 1e3), high = round(use[1] / 1e6, 1e3),
        gain = round(r.getDouble("gain_dbi"), 10.0), design = Design(r.getString("type"), plain(hz / 1e6), all = mapOf(r.getString("type") to params)))
}

@Composable
private fun Result(r: JSONObject, d: Design, preset: JSONObject?, save: (Antenna) -> Unit) {
    val simulated = r.getString("method") == "simulated"
    val title = native(r.getString("title"))
    val hz = r.getDouble("freq_hz")
    val (zr, zx) = r.getJSONArray("z").numbers()
    val match = r.getJSONArray("match").objects().first { it.getInt("z0") == d.z0 }
    val swr = match.getDouble("swr")
    val use = r.optJSONArray("usable_hz")?.numbers()
    val open = r.getJSONObject("bands").optJSONObject("matched")?.optJSONArray("3")?.let { it.optBoolean(2) || it.optBoolean(3) } == true

    Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text("$title, ${megahertz(hz, 7)} MHz", fontSize = 18.sp, fontWeight = FontWeight.Bold)
            Text(native(r.getString("method")), Modifier.padding(top = 3.dp).border(1.dp, (if (simulated) GoodColor else Warn).copy(alpha = 0.5f), RoundedCornerShape(9.dp)).padding(8.dp, 1.dp),
                color = if (simulated) GoodColor else Warn, fontSize = 11.sp)
        }
        Button({ save(kept(r, title)) }) { Text(stringResource(R.string.ant_save)) }
    }
    Facts(listOfNotNull(
        Fact(stringResource(R.string.ant_gain), "${fixed(r.getDouble("gain_dbi"))} dBi", stringResource(R.string.ant_gain_at, fixed(r.getDouble("peak_el"), 0)), Accent),
        Fact(stringResource(R.string.ant_swr_on, d.z0), if (swr > 50) "> 50" else fixed(swr, 2), stringResource(R.string.ant_mismatch, fixed(match.getDouble("mismatch_db"))), if (swr <= 2) GoodColor else if (swr <= 3) Color.White else Warn),
        Fact(stringResource(R.string.ant_impedance), ohms(zr, zx), stringResource(R.string.ant_at_feed)),
        Fact(stringResource(R.string.ant_usable), use?.let { "${megahertz(it[0], 4)}–${megahertz(it[1], 4)} MHz" } ?: stringResource(R.string.ant_not_resonant),
            if (use == null) stringResource(R.string.ant_tune_first) else stringResource(R.string.ant_usable_note, if (r.getString("type") == "discone") "2–2.5" else "3") + if (open) stringResource(R.string.ant_or_wider) else ""),
        Fact(stringResource(R.string.ant_polarisation), native(r.getString("polarisation")), r.double("axial_ratio_db")?.let { stringResource(R.string.ant_axial, fixed(it)) }.orEmpty()),
        r.double("front_back_db")?.takeIf { it > 3 }?.let { fb -> Fact(stringResource(R.string.ant_front_back), "${fixed(fb, 0)} dB", r.double("beam_az")?.let { stringResource(R.string.ant_beam_wide, fixed(it, 0)) }.orEmpty()) },
        r.getDouble("efficiency").let { Fact(stringResource(R.string.ant_efficiency), "${fixed(it * 100, if (it > 0.1) 0 else 1)} %", if (simulated) stringResource(R.string.ant_eff_note) else native("estimate")) },
    ))
    r.optJSONObject("suitability")?.let { f ->
        val (word, color) = when (f.getString("rating")) { "good" -> R.string.ant_good to GoodColor; "fair" -> R.string.ant_fair to Warn; else -> R.string.ant_poor to BadColor }
        Column(Modifier.fillMaxWidth().background(color.copy(alpha = 0.08f), RoundedCornerShape(8.dp)).border(1.dp, color.copy(alpha = 0.35f), RoundedCornerShape(8.dp)).padding(10.dp, 8.dp)) {
            Text(stringResource(word, native(f.getString("preset"))), color = color, fontSize = 14.sp, fontWeight = FontWeight.Bold)
            for (w in f.getJSONArray("reasons").strings()) Text("• " + native(w), fontSize = 13.sp, lineHeight = 18.sp)
        }
    }
    for (w in r.getJSONArray("warnings").strings()) Note("⚠ " + native(w))

    var solid by rememberSaveable { mutableStateOf(false) }
    val drawing = r.getJSONObject("drawing")
    Card(stringResource(R.string.ant_drawing), note = if (solid) stringResource(R.string.ant_turn_it) else stringResource(R.string.ant_to_scale, native(drawing.getString("view")))) {
        ChipRow(Modifier.offset(x = (-12).dp)) {
            SmallChip(stringResource(R.string.ant_plan), !solid) { solid = false }
            SmallChip("3D", solid) { solid = true }
        }
        if (solid) AntennaSolid(drawing) else AntennaDrawing(drawing)
    }
    Dimensions(r, title, hz)
    val sweep = r.optJSONObject("sweep")
    if (sweep == null) Card(stringResource(R.string.ant_swr)) { Small(stringResource(R.string.ant_no_curve)) }
    else Two({ SwrCard(sweep, zr, d.z0, hz, use, preset, it) }, { ImpedanceCard(sweep, hz, it) })
    Patterns(r)
    Card(stringResource(R.string.ant_matching)) {
        ChipRow(Modifier.offset(x = (-12).dp)) { for (z in listOf(50, 75)) SmallChip(stringResource(R.string.ant_to_ohm, z), d.z0 == z) { Antennas.setDesign(d.copy(z0 = z)) } }
        Bullets(match.getJSONArray("steps").strings())
    }
    Card(stringResource(R.string.ant_notes)) { Bullets(r.getJSONArray("notes").strings()) }
    Cover(r)
    Card(stringResource(R.string.ant_about)) {
        val q = r.optJSONObject("quality")
        Small(if (q == null) stringResource(R.string.ant_about_estimate) else stringResource(R.string.ant_about_simulated, q.getInt("segments"), fixed(q.getDouble("power_balance") * 100),
            stringResource(if (r.getBoolean("ground")) R.string.ant_over_ground else R.string.ant_free_space)))
    }
    Spacer(Modifier.height(8.dp))
}

@Composable
private fun Bullets(list: List<String>) { for (t in list) Text("• " + native(t), Modifier.padding(vertical = 3.dp), fontSize = 13.sp, lineHeight = 18.sp) }

@Composable
private fun Dimensions(r: JSONObject, title: String, hz: Double) {
    class Row(val label: String, val value: String, val note: String)
    val context = LocalContext.current
    val rows = r.getJSONArray("dims").objects().map { x ->
        val mm = x.double("mm")?.let { if (it >= 10_000) "${fixed(it / 1000, 2)} m" else "${fixed(it, if (r.getDouble("wavelength_mm") < 500 || it < 100) 1 else 0)} mm" }
        val text = x.text("text")?.let { native(it) }
        Row(native(x.getString("label")), mm ?: text.orEmpty(), listOfNotNull(text.takeIf { mm != null }, native(x.getString("note")).ifEmpty { null }).joinToString(", "))
    }
    val all = "$title, ${megahertz(hz, 7)} MHz\n" + rows.joinToString("\n") { "${it.label}: ${it.value}" + if (it.note.isEmpty()) "" else " (${it.note})" }
    Card(stringResource(R.string.ant_dimensions)) {
        for (x in rows) Column(Modifier.padding(vertical = 4.dp)) {
            val long = x.value.length > 16
            Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) {
                Text(x.label, Modifier.weight(1f), fontSize = 14.sp)
                if (!long) Text(x.value, fontSize = 14.sp, fontWeight = FontWeight.Bold, color = Accent)
            }
            if (long) Text(x.value, fontSize = 13.sp, color = Accent)
            if (x.note.isNotEmpty()) Small(x.note)
        }
        FlowRow(Modifier.padding(top = 6.dp), Arrangement.spacedBy(8.dp), Arrangement.spacedBy(8.dp)) {
            Action(stringResource(R.string.ant_copy)) { copyText(context, all) }
            Action(stringResource(R.string.ant_share)) { shareText(context, title, all) }
        }
    }
}

@Composable
private fun SwrCard(s: JSONObject, r0: Double, z0: Int, hz: Double, use: List<Double>?, preset: JSONObject?, modifier: Modifier) {
    val r = s.getJSONArray("r").numbers()
    val x = s.getJSONArray("x").numbers()
    val curves = buildList {
        add(Curve("50 Ω", Hues[0], s.getJSONArray("swr50").numbers()))
        add(Curve("75 Ω", Hues[1], s.getJSONArray("swr75").numbers()))
        if (abs(r0 - z0) >= 0.03 * z0) add(Curve(stringResource(R.string.ant_after_match, fixed(r0, 0), z0), Hues[2], r.indices.map { i ->
            val g = sqrt(((r[i] - r0) * (r[i] - r0) + x[i] * x[i]) / ((r[i] + r0) * (r[i] + r0) + x[i] * x[i]))
            min(99.0, (1 + g) / max(1 - g, 1e-3))
        }, true))
    }
    val zones = listOfNotNull(use?.let { Zone(stringResource(R.string.ant_usable), GoodColor.copy(alpha = 0.12f), it[0] / 1e6, it[1] / 1e6) },
        preset?.let { Zone(native(it.getString("title")), Color.White.copy(alpha = 0.14f), it.getDouble("lo_hz") / 1e6, it.getDouble("hi_hz") / 1e6) })
    Card(stringResource(R.string.ant_swr), modifier, stringResource(R.string.ant_swr_note)) {
        LineChart(s.getJSONArray("f").numbers().map { it / 1e6 }, curves, 1.0, 5.0, "MHz", stringResource(R.string.ant_swr), { if (it > 20) "> 20" else fixed(it, 2) }, marks = listOf(1.0, 2.0, 3.0, 4.0, 5.0),
            mark = hz / 1e6 to stringResource(R.string.ant_mark), limits = listOf(2.0, 3.0), zones = zones)
    }
}

@Composable
private fun ImpedanceCard(s: JSONObject, hz: Double, modifier: Modifier) {
    val curves = listOf(Curve(stringResource(R.string.ant_resistance), Hues[0], s.getJSONArray("r").numbers()), Curve(stringResource(R.string.ant_reactance), Hues[1], s.getJSONArray("x").numbers()))
    val low = curves.minOf { it.y.min() }
    val high = curves.maxOf { it.y.max() }
    val pad = ((high - low) * 0.06).takeIf { it > 0 } ?: 5.0
    Card(stringResource(R.string.ant_feed_z), modifier, stringResource(R.string.ant_feed_z_note)) {
        LineChart(s.getJSONArray("f").numbers().map { it / 1e6 }, curves, max(-600.0, low - pad), min(1200.0, high + pad), "MHz", "Ω", { "${fixed(it, 0)} Ω" }, mark = hz / 1e6 to stringResource(R.string.ant_mark))
    }
}

@Composable
private fun Patterns(r: JSONObject) {
    val p = r.getJSONObject("pattern")
    val right = r.getString("polarisation").startsWith("right")
    val wanted = stringResource(R.string.ant_wanted, if (right) "RHCP" else "LHCP")
    val opposite = stringResource(R.string.ant_opposite)
    val gain = stringResource(R.string.ant_gain)
    fun curves(k: String) = if (p.has("${k}_co")) listOf(Curve(wanted, Hues[0], p.getJSONArray("${k}_co").numbers()), Curve(opposite, Hues[1], p.getJSONArray("${k}_cx").numbers()))
        else listOf(Curve(gain, Hues[0], p.getJSONArray(k).numbers()))
    val peak = max(r.getDouble("gain_dbi"), -30.0)
    val below = stringResource(R.string.ant_below_40)
    val elevation = stringResource(R.string.ant_elevation_at)
    val behind = stringResource(R.string.ant_behind)
    val azimuth = stringResource(R.string.ant_azimuth_at)
    Two({ m -> Card(stringResource(R.string.ant_elevation), m, stringResource(R.string.ant_elevation_note, fixed(p.getDouble("el_az"), 0))) {
        PolarChart(curves("el"), peak, true, "dBi", { a -> elevation.format(fixed((if (a <= 90) a else if (a <= 270) 180 - a else a - 360).toDouble(), 0)) + if (a in 91..269) behind else "" }, below)
    } }, { m -> Card(stringResource(R.string.ant_azimuth), m, stringResource(R.string.ant_azimuth_note, fixed(p.getDouble("az_el"), 0))) {
        PolarChart(curves("az"), peak, false, "dBi", { azimuth.format("$it") }, below)
    } })
}

@Composable
private fun Cover(r: JSONObject) = Card(stringResource(R.string.ant_cover), note = stringResource(R.string.ant_cover_note)) {
    val rows = r.getJSONArray("cover").objects()
    val round = "circular" in r.getString("polarisation") && rows[0].has("rhcp")
    val head = listOf(R.string.ant_elevation_short, R.string.ant_average, R.string.ant_lowest, R.string.ant_highest).map { stringResource(it) } + if (round) listOf("RHCP") else emptyList()
    Table(head, rows.map { c -> Cells(listOf("${c.getInt("el")}°") + (listOf("avg", "min", "max") + if (round) listOf("rhcp") else emptyList()).map { k -> c.getDouble(k).let { if (it < -40) "< −40" else fixed(it) } }) }, 72.dp, 62.dp)
}
