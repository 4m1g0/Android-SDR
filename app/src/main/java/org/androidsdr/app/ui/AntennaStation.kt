package org.androidsdr.app.ui

import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.math.MathContext
import kotlin.math.max
import kotlin.math.sqrt
import org.androidsdr.app.Antenna
import org.androidsdr.app.AntennaState
import org.androidsdr.app.Antennas
import org.androidsdr.app.Native
import org.androidsdr.app.R
import org.androidsdr.app.double
import org.androidsdr.app.number
import org.androidsdr.app.objects
import org.androidsdr.app.plain
import org.androidsdr.app.text
import org.json.JSONArray
import org.json.JSONObject

private val GROUPS = listOf(
    R.string.ant_cable to listOf("freq_hz", "coax", "length_m", "connectors", "connector"),
    R.string.ant_receiver to listOf("rx_nf_db", "lna_gain_db", "lna_nf_db", "pre_loss_db", "noise", "bandwidth_hz"),
    R.string.ant_path to listOf("antenna_gain_dbi", "distance_km", "height_m", "remote_height_m", "remote_w", "snr_db"),
)
/** What nobody types in hertz: the unit shown and its size. */
private val UNITS = mapOf("freq_hz" to ("MHz" to 1e6), "bandwidth_hz" to ("kHz" to 1e3))

private fun rounded(v: Double, digits: Int) = v.toBigDecimal().round(MathContext(digits)).stripTrailingZeros().toPlainString()

/** Its fields, those that are known; the others stay as they were. */
private fun from(a: Antenna, old: Map<String, String>, cables: Set<String>) = old + listOfNotNull("freq_hz" to rounded(sqrt(a.low * a.high) * 1e6, 5),
    a.gain?.let { "antenna_gain_dbi" to plain(it) }, a.cable.takeIf { it in cables }?.let { "coax" to it }, a.cableLength?.let { "length_m" to plain(it) },
    a.ampGain?.let { "lna_gain_db" to plain(it) }, a.ampNoise?.let { "lna_nf_db" to plain(it) })

/** Loss of the cable, noise of the station and reach of the link. */
@Composable
fun Station(info: JSONObject, s: AntennaState, modifier: Modifier) {
    val fields = remember(info) { info.getJSONArray("station").objects().associateBy { it.getString("name") } }
    val cables = remember(info) { info.getJSONArray("coax").objects().map { it.getString("name") }.toSet() }
    val values = mapOf("freq_hz" to "145000000") + s.station
    val params = values.entries.joinToString("") { "${it.key}=${it.value}\n" }
    val c = calculated(params) { Native.antennaStation(params) }
    var picked by rememberSaveable { mutableStateOf("") }
    val wrong = fields.values.firstOrNull { f -> values[f.getString("name")]?.let { v -> f.getString("kind") == "num" && number(v).let { it == null || it < f.getDouble("min") || it > f.getDouble("max") } } == true }
    FormAndResult(modifier, {
        Choice(stringResource(R.string.ant_start_from), picked, listOf("" to stringResource(if (s.antennas.isEmpty()) R.string.ant_none_saved else R.string.ant_choose)) + s.antennas.map { it.id to it.name }) { id ->
            picked = id
            s.antennas.find { it.id == id }?.let { Antennas.setStation(from(it, s.station, cables)) }
        }
        for ((title, names) in GROUPS) {
            Text(stringResource(title), Modifier.padding(top = 10.dp, bottom = 2.dp), color = Accent, fontWeight = FontWeight.Bold, fontSize = 14.sp)
            for (name in names) {
                val f = fields.getValue(name)
                val label = native(f.getString("label"))
                fun set(v: String) = Antennas.setStation(if (v.isBlank()) s.station - name else s.station + (name to v))
                if (f.getString("kind") == "choice") {
                    val options = f.getJSONArray("options").let { a -> List(a.length()) { a.getString(it) } }
                    Choice(label, values[name] ?: f.getString("default"), options.map { it to native(it) }) { set(it) }
                } else {
                    val (unit, size) = UNITS[name] ?: (f.getString("unit") to 1.0)
                    val shown = values[name]?.let { v -> number(v)?.let { plain(it / size) } ?: v }.orEmpty()
                    NumberRow(label, shown, unit, plain(f.getDouble("default") / size), low = f.getDouble("min") / size, high = f.getDouble("max") / size) { v -> set(number(v)?.let { plain(it * size) } ?: v) }
                }
            }
        }
    }) {
        val r = c.json
        if (wrong != null) Note(stringResource(R.string.ant_check_field, native(wrong.getString("label"))), BadColor)
        else r?.text("error")?.let { Note(native(it), BadColor) }
        if (r != null && !r.has("error")) Results(r, values, Modifier.alpha(if (c.now) 1f else 0.5f))
    }
}

@Composable
private fun Results(r: JSONObject, values: Map<String, String>, modifier: Modifier) {
    val link = r.getJSONObject("link")
    val free = link.getDouble("fspl_db")
    val ground = link.double("two_ray_db")
    val received = link.double("received_dbm")
    val length = plain(r.getDouble("length_m"))
    val chains = r.getJSONArray("chains").objects()
    val best = chains.minOf { it.getDouble("t_sys_k") }
    Facts(listOfNotNull(
        Fact(stringResource(R.string.ant_cable_loss), "${fixed(r.getDouble("coax_db"))} dB", "${r.getString("coax")}, $length m", Accent),
        Fact(stringResource(R.string.ant_connectors), "${fixed(r.getDouble("connectors_db"), 2)} dB", stringResource(R.string.ant_rule_of_thumb)),
        Fact(stringResource(R.string.ant_delivered), "${fixed(r.getDouble("delivered_pct"), 0)} %", stringResource(R.string.ant_delivered_note)),
        Fact(stringResource(R.string.ant_path_loss), "${fixed(max(free, ground ?: free), 0)} dB", stringResource(R.string.ant_free_space_db, fixed(free, 0))),
        link.double("horizon_km")?.let { Fact(stringResource(R.string.ant_horizon), "${fixed(it, 0)} km", stringResource(R.string.ant_horizon_note)) },
    ))
    Note(native(r.getString("advice")), Accent)
    if (link.optBoolean("beyond_horizon")) Note("⚠ " + stringResource(R.string.ant_beyond, values["distance_km"] ?: "20"))
    Card(stringResource(R.string.ant_where_amp), modifier) {
        val head = listOf(R.string.ant_setup, R.string.ant_system_nf, R.string.ant_floor, R.string.ant_own_noise) + if (received != null) listOf(R.string.ant_snr, R.string.ant_margin) else emptyList()
        Table(head.map { stringResource(it) }, chains.map { c ->
            val top = c.getDouble("t_sys_k") == best
            Cells(listOf(native(c.getString("name")) + if (top) " ✓" else "", "${fixed(c.getDouble("nf_db"))} dB", "${fixed(c.getDouble("floor_dbm"))} dBm", "${fixed(c.getDouble("loss_vs_ideal_db"))} dB") +
                if (received != null) listOf("${fixed(c.getDouble("snr_db"))} dB", "${fixed(c.getDouble("margin_db"))} dB") else emptyList(), top)
        }, 118.dp, 84.dp, 38.dp)
        Small(stringResource(R.string.ant_noise_note, plain((number(values["bandwidth_hz"].orEmpty()) ?: 12_500.0) / 1e3), fixed(r.getDouble("t_ant_k"), 0), native(values["noise"] ?: "residential")) +
            if (r.optBoolean("noise_extrapolated")) " " + stringResource(R.string.ant_extrapolated) else "", Modifier.padding(top = 6.dp))
    }
    Card(stringResource(R.string.ant_path)) {
        val rows = listOfNotNull(R.string.ant_free_loss to "${fixed(free)} dB", ground?.let { R.string.ant_two_ray to "${fixed(it)} dB" },
            link.double("breakpoint_km")?.let { R.string.ant_breakpoint to if (it < 1) "${fixed(it * 1000, 0)} m" else "${fixed(it)} km" }, received?.let { R.string.ant_at_antenna to "${fixed(it)} dBm" })
        for ((name, value) in rows) Named(stringResource(name), value)
        Small(stringResource(R.string.ant_path_note), Modifier.padding(top = 6.dp))
    }
    val table = r.getJSONObject("table")
    fun JSONArray.list() = List(length()) { getDouble(it) }
    Card(stringResource(R.string.ant_cables), note = stringResource(R.string.ant_cables_note)) {
        Table(listOf(stringResource(R.string.ant_cable), stringResource(R.string.ant_yours, length)) + table.getJSONArray("freqs").list().map { "${fixed(it / 1e6, 0)} MHz" } + stringResource(R.string.ant_source),
            table.getJSONArray("rows").objects().map { x ->
                Cells(listOf(x.getString("name"), "${fixed(x.getDouble("here_db"))} dB") + x.getJSONArray("db_100m").list().map { fixed(it) } + native(x.getString("source")), x.getString("name") == r.getString("coax"))
            }, 112.dp, 72.dp)
    }
    Spacer(Modifier.height(8.dp))
}
