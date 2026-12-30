package org.lizardapps.sdr.ui

import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.background
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import kotlin.math.sqrt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.lizardapps.sdr.Antenna
import org.lizardapps.sdr.AntennaState
import org.lizardapps.sdr.Antennas
import org.lizardapps.sdr.AppId
import org.lizardapps.sdr.Native
import org.lizardapps.sdr.POLARISATIONS
import org.lizardapps.sdr.R
import org.lizardapps.sdr.number
import org.lizardapps.sdr.objects
import org.lizardapps.sdr.plain
import org.lizardapps.sdr.text
import org.json.JSONObject

/** Usual bands of the applications in MHz: the page says when no antenna covers one. Those that go everywhere have none. */
private val BANDS = mapOf(AppId.FM to (87.5 to 108.0), AppId.TETRA to (380.0 to 400.0), AppId.ADSB to (1089.0 to 1091.0), AppId.APRS to (144.79 to 144.81), AppId.ISM to (433.05 to 434.79),
    AppId.LORA to (863.0 to 870.0), AppId.SAT to (137.0 to 138.0), AppId.AIS to (161.95 to 162.05), AppId.SONDE to (400.0 to 406.0))

private fun range(low: Double, high: Double) = "${plain(low)}–${plain(high)} MHz"

@Composable
fun polarisation(p: String) = if (p == "RHCP" || p == "LHCP") p else native(p)

@Composable
fun MyAntennas(info: JSONObject, s: AntennaState, modifier: Modifier, design: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var editing by remember { mutableStateOf<Antenna?>(null) }
    var deleting by remember { mutableStateOf<Antenna?>(null) }
    var said by remember { mutableStateOf<Pair<String, Boolean>?>(null) }       // and whether it is bad news
    val badFile = stringResource(R.string.ant_bad_file)
    val imported = stringResource(R.string.ant_imported)
    val saved = stringResource(R.string.ant_exported)
    val notSaved = stringResource(R.string.not_saved)
    val input = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri != null) scope.launch {
            val n = withContext(Dispatchers.IO) { runCatching { context.contentResolver.openInputStream(uri)!!.use { it.reader().run { val c = CharArray(1 shl 20); var n = 0; while (n < c.size) { val k = read(c, n, c.size - n); if (k < 0) break; n += k }; String(c, 0, n) } } }.getOrNull()?.let(Antennas::import) }
            said = if (n == null) badFile to true else imported.format(n) to false
        }
    }
    val output = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri: Uri? ->
        if (uri != null) scope.launch {
            val ok = withContext(Dispatchers.IO) { runCatching { context.contentResolver.openOutputStream(uri, "wt")!!.use { it.write(Antennas.exported().toByteArray()) } }.isSuccess }
            said = if (ok) saved to false else notSaved to true
        }
    }
    Column(modifier.verticalScroll(rememberScrollState()).padding(horizontal = 12.dp).padding(bottom = 12.dp), Arrangement.spacedBy(10.dp)) {
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Button({ editing = Antenna(name = "", low = 0.0, high = 0.0) }) { Text(stringResource(R.string.ant_add)) }
            Action(stringResource(R.string.ant_import)) { input.launch(arrayOf("application/json", "text/plain", "application/octet-stream")) }
            if (s.antennas.isNotEmpty()) {
                Action(stringResource(R.string.ant_export)) { output.launch("websdr-antennas.json") }
                Action(stringResource(R.string.ant_share)) { shareText(context, "websdr-antennas.json", Antennas.exported()) }
            }
        }
        said?.let { (t, bad) -> Note(t, if (bad) BadColor else GoodColor) }
        s.damaged?.let { Note("⚠ " + stringResource(it)) }
        if (s.antennas.isEmpty()) Small(stringResource(R.string.ant_empty), Modifier.padding(vertical = 16.dp))
        else {
            val missing = BANDS.filter { (_, b) -> s.antennas.none { it.low <= b.first && it.high >= b.second } }.map { (a, b) -> "${stringResource(a.title)} (${range(b.first, b.second)})" }
            if (missing.isNotEmpty()) Note(stringResource(R.string.ant_uncovered, missing.joinToString(", ")))
        }
        for (a in s.antennas) Card(a.name, note = listOf(a.type, range(a.low, a.high)).filter { it.isNotEmpty() }.joinToString(" · ")) {
            val cable = (a.cable.ifEmpty { stringResource(R.string.ant_cable) } + a.cableLength?.let { " ${plain(it)} m" }.orEmpty() + a.cableLoss?.let { " (${plain(it)} dB)" }.orEmpty()).takeIf { a.cable.isNotEmpty() || a.cableLength != null }
            val amp = a.ampGain?.let { stringResource(R.string.ant_amplifier, plain(it)) + a.ampNoise?.let { n -> ", NF ${plain(n)} dB" }.orEmpty() }
            Text(listOfNotNull(a.gain?.let { "${plain(it)} dBi" }, polarisation(a.polarisation), cable, amp).joinToString(" · "), fontSize = 13.sp)
            if (a.notes.isNotEmpty()) Small(a.notes, Modifier.padding(top = 4.dp))
            FlowRow(Modifier.padding(top = 8.dp), Arrangement.spacedBy(8.dp), Arrangement.spacedBy(4.dp)) {
                Action(stringResource(R.string.ant_edit)) { editing = a }
                a.design?.let { d -> Action(stringResource(R.string.ant_open_design)) {
                    val hz = d.hz
                    val band = info.getJSONArray("presets").objects().filter { hz in it.getDouble("lo_hz")..it.getDouble("hi_hz") }.minByOrNull { it.getDouble("hi_hz") - it.getDouble("lo_hz") }
                    Antennas.setDesign(s.design.copy(type = d.type, mhz = d.mhz, preset = band?.getString("id").orEmpty(), all = s.design.all + (d.type to d.params)))
                    design()
                } }
                Action(stringResource(R.string.ant_delete), color = BadColor) { deleting = a }
            }
        }
    }
    editing?.let { AntennaEditor(it, info) { editing = null } }
    deleting?.let { a -> Confirm(stringResource(R.string.ant_delete_one, a.name), { deleting = null }) { Antennas.delete(a) } }
}

@Composable
fun Confirm(question: String, close: () -> Unit, yes: () -> Unit) = AlertDialog(close, { TextButton({ yes(); close() }) { Text(stringResource(R.string.ant_delete), color = BadColor) } },
    dismissButton = { TextButton(close) { Text(stringResource(R.string.cancel)) } }, text = { Text(question) })

/** A dialog with a form as tall as the screen allows. */
@Composable
fun FormDialog(title: String, accept: String, ready: Boolean, close: () -> Unit, save: () -> Unit, content: @Composable () -> Unit) =
    Dialog(close, DialogProperties(usePlatformDefaultWidth = false, dismissOnClickOutside = false)) {
        Column(Modifier.padding(12.dp).imePadding().widthIn(max = 460.dp).fillMaxWidth().background(Colors.surface, RoundedCornerShape(16.dp)).padding(16.dp)) {
            Text(title, fontSize = 18.sp, fontWeight = FontWeight.Bold)
            Column(Modifier.weight(1f, false).verticalScroll(rememberScrollState()).padding(vertical = 8.dp)) { content() }
            Row(Modifier.fillMaxWidth(), Arrangement.End, Alignment.CenterVertically) {
                TextButton(close) { Text(stringResource(R.string.cancel)) }
                Button(save, enabled = ready) { Text(accept) }
            }
        }
    }

@Composable
fun TextRow(label: String, value: String, hint: String = "", lines: Int = 1, set: (String) -> Unit) = Column(Modifier.fillMaxWidth().padding(vertical = 3.dp)) {
    Text(label, Modifier.padding(bottom = 3.dp), fontSize = 13.sp)
    Field(value, set, Modifier.fillMaxWidth(), hint, lines = lines)
}

/** Adds the antenna, if it has no id, or changes it. */
@Composable
fun AntennaEditor(a: Antenna, info: JSONObject, close: () -> Unit) {
    fun shown(v: Double?) = v?.let(::plain).orEmpty()
    var name by remember { mutableStateOf(a.name) }
    var type by remember { mutableStateOf(a.type) }
    var pol by remember { mutableStateOf(a.polarisation) }
    var cable by remember { mutableStateOf(a.cable) }
    var notes by remember { mutableStateOf(a.notes) }
    val start = listOf(a.low.takeIf { it > 0 }, a.high.takeIf { it > 0 }, a.gain, a.cableLength, a.cableLoss, a.ampGain, a.ampNoise).map(::shown)
    var typed by remember { mutableStateOf(start) }
    var failed by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    val cables = remember(info) { info.getJSONArray("coax").objects().map { it.getString("name") } }
    val limits = listOf(0.001 to 10_000.0, 0.001 to 10_000.0, -60.0 to 60.0, 0.0 to 1000.0, 0.0 to 200.0, 0.0 to 80.0, 0.0 to 30.0)
    val v = typed.map(::number)
    val valid = typed.indices.all { i -> typed[i].isBlank() || v[i]?.let { it in limits[i].first..limits[i].second } == true }
    val low = v[0]
    val high = v[1]
    val ready = name.isNotBlank() && valid && low != null && high != null && low < high
    @Composable fun row(i: Int, label: Int, unit: String) = NumberRow(stringResource(label), typed[i], unit, low = limits[i].first, high = limits[i].second) { t -> typed = typed.toMutableList().also { it[i] = t } }

    FormDialog(stringResource(if (a.id.isEmpty()) R.string.ant_new else R.string.ant_edit_title), stringResource(R.string.ant_save), ready, close, {
        val one = a.copy(name = name.trim(), type = type.trim(), polarisation = pol, low = low!!, high = high!!, gain = v[2], cable = cable, cableLength = v[3], cableLoss = v[4], ampGain = v[5], ampNoise = v[6], notes = notes.trim())
        if (Antennas.save(one)) close() else failed = true
    }) {
        TextRow(stringResource(R.string.name), name) { name = it.take(60) }
        TextRow(stringResource(R.string.ant_type), type) { type = it.take(40) }
        Choice(stringResource(R.string.ant_polarisation), pol, POLARISATIONS.map { it to polarisation(it) }) { pol = it }
        row(0, R.string.ant_from, "MHz")
        row(1, R.string.ant_to, "MHz")
        if (low != null && high != null && low >= high) Note(stringResource(R.string.ant_bad_range), BadColor)
        row(2, R.string.ant_gain, "dBi")
        Choice(stringResource(R.string.ant_cable), cable, listOf("" to stringResource(R.string.ant_unknown)) + (cables + listOf(cable).filter { it.isNotEmpty() && it !in cables }).map { it to it }) { cable = it }
        row(3, R.string.ant_cable_length, "m")
        row(4, R.string.ant_cable_loss, "dB")
        val length = v[3]
        if (cable in cables && length != null && low != null && high != null && valid) Action(stringResource(R.string.ant_calculate_loss)) {
            scope.launch {
                val r = withContext(Dispatchers.Default) { JSONObject(String(Native.antennaStation("freq_hz=${plain(sqrt(low * high) * 1e6)}\ncoax=$cable\nlength_m=$length\n"))) }
                if (r.text("error") == null) typed = typed.toMutableList().also { it[4] = plain(Math.round(r.getDouble("coax_db") * 10) / 10.0) }
            }
        }
        row(5, R.string.ant_amp_gain, "dB")
        row(6, R.string.ant_amp_noise, "dB")
        TextRow(stringResource(R.string.ant_own_notes), notes, lines = 3) { notes = it.take(1000) }
        if (failed) Note(stringResource(R.string.ant_full), BadColor)
    }
}
