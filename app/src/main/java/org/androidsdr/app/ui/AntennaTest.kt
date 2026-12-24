package org.androidsdr.app.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.text.DateFormat
import java.util.Date
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.sin
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.androidsdr.app.AntennaState
import org.androidsdr.app.Antennas
import org.androidsdr.app.CHECK
import org.androidsdr.app.FieldTest
import org.androidsdr.app.Native
import org.androidsdr.app.POSITIONS
import org.androidsdr.app.Phase
import org.androidsdr.app.R
import org.androidsdr.app.Radio
import org.androidsdr.app.RadioState
import org.androidsdr.app.Run
import org.androidsdr.app.RunResult
import org.androidsdr.app.TestResult
import org.androidsdr.app.Trouble
import org.androidsdr.app.csv
import org.androidsdr.app.double
import org.androidsdr.app.leastDistance
import org.androidsdr.app.number
import org.androidsdr.app.plain
import org.androidsdr.app.results
import org.json.JSONObject

private fun signed(v: Double) = (if (v > 0.05) "+" else "") + fixed(v)
private fun degrees(t: FieldTest, i: Int) = plain(Math.round(i * t.step * 10) / 10.0) + "°"

// ---- the tests kept

@Composable
fun TestList(s: AntennaState, modifier: Modifier) {
    var editing by remember { mutableStateOf<FieldTest?>(null) }
    var deleting by remember { mutableStateOf<FieldTest?>(null) }
    val day = remember { DateFormat.getDateInstance(DateFormat.MEDIUM) }
    val fresh = stringResource(R.string.ant_test_name, day.format(Date()))
    Column(modifier.verticalScroll(rememberScrollState()).padding(horizontal = 12.dp).padding(bottom = 12.dp), Arrangement.spacedBy(10.dp)) {
        Button({
            val last = s.tests.firstOrNull() ?: FieldTest("", "", 0, Radio.state.value.vfo)
            editing = FieldTest("", fresh, 0, Radio.state.value.vfo, last.width, last.bursts, Radio.state.value.gain.takeIf { it >= 0 } ?: 200, null, last.positions, last.turn)
        }) { Text(stringResource(R.string.ant_new_test)) }
        s.damaged?.let { Note("⚠ " + stringResource(it)) }
        for (t in s.tests) Card(t.name, note = listOfNotNull("${megahertz(t.hz, 7)} MHz", day.format(Date(t.created)), t.distance?.let { "${plain(it)} m" }).joinToString(" · ")) {
            Text(if (t.runs.isEmpty()) stringResource(R.string.ant_no_runs) else t.runs.joinToString(", ") { it.name }, fontSize = 13.sp)
            FlowRow(Modifier.padding(top = 8.dp), Arrangement.spacedBy(8.dp)) {
                Action(stringResource(R.string.ant_open)) { Antennas.open(t.id) }
                Action(stringResource(R.string.ant_delete), color = BadColor) { deleting = t }
            }
        }
        Card(stringResource(R.string.ant_how)) {
            for ((i, t) in listOf(R.string.ant_how_1, R.string.ant_how_2, R.string.ant_how_3, R.string.ant_how_4).withIndex()) Text("${i + 1}. " + stringResource(t), Modifier.padding(vertical = 3.dp), fontSize = 13.sp, lineHeight = 18.sp)
            Small(stringResource(R.string.ant_how_note), Modifier.padding(top = 4.dp))
        }
    }
    editing?.let { TestSettings(it) { editing = null } }
    deleting?.let { t -> Confirm(stringResource(R.string.ant_delete_test, t.name), { deleting = null }) { Antennas.deleteTest(t) } }
}

/** What would make the measurements incomparable is fixed once there is one. */
@Composable
private fun TestSettings(t: FieldTest, close: () -> Unit) {
    val fresh = t.id.isEmpty()
    val free = !t.locked
    var name by remember { mutableStateOf(t.name) }
    var mhz by remember { mutableStateOf(plain(t.hz / 1e6)) }
    var khz by remember { mutableStateOf(plain(t.width / 1e3)) }
    var metres by remember { mutableStateOf(t.distance?.let(::plain).orEmpty()) }
    var bursts by remember { mutableStateOf(t.bursts) }
    var positions by remember { mutableStateOf(t.positions) }
    var turn by remember { mutableStateOf(t.turn) }
    val radio by Radio.state.collectAsStateWithLifecycle()
    val (low, high) = radio.lowest / 1e6 to radio.highest / 1e6
    val f = number(mhz)?.takeIf { it in low..high }
    val w = number(khz)?.takeIf { it in 5.0..250.0 }
    val d = number(metres)?.takeIf { it in 0.1..100_000.0 }
    FormDialog(stringResource(if (fresh) R.string.ant_new_test else R.string.ant_test_settings), stringResource(if (fresh) R.string.ant_continue else R.string.ant_save),
        name.isNotBlank() && (f != null && w != null || !free) && (metres.isBlank() || d != null), close, {
            val one = t.copy(name = name.trim(), distance = d)
            val id = Antennas.saveTest(if (free) one.copy(hz = Math.round(f!! * 1e6).toDouble(), width = Math.round(w!! * 1e3).toInt(), bursts = bursts, positions = positions, turn = turn) else one)
            if (free) Antennas.open(id)
            close()
        }) {
        if (!free) Note(stringResource(R.string.ant_locked))
        TextRow(stringResource(R.string.name), name) { name = it.take(60) }
        NumberRow(stringResource(R.string.ant_transmitter), mhz, "MHz", low = low, high = high, enabled = free) { mhz = it }
        Choice(stringResource(R.string.ant_signal), "$bursts", listOf("false" to stringResource(R.string.ant_continuous), "true" to stringResource(R.string.ant_bursts)), enabled = free) {
            bursts = it == "true"
            khz = if (bursts) "150" else "30"
        }
        NumberRow(stringResource(R.string.ant_width), khz, "kHz", low = 5.0, high = 250.0, enabled = free) { khz = it }
        NumberRow(stringResource(R.string.ant_distance), metres, "m") { metres = it }
        val least = leastDistance(f?.times(1e6) ?: t.hz)
        Small(stringResource(R.string.ant_least, fixed(least, if (least < 10) 1 else 0)))
        if (d != null && d < least) Note("⚠ " + stringResource(R.string.ant_too_near))
        val one = stringResource(R.string.ant_only_gain)
        val every = stringResource(R.string.ant_every)
        Choice(stringResource(R.string.ant_positions), "$positions", POSITIONS.map { "$it" to if (it == 1) one else every.format(it, plain(360.0 / it)) }, enabled = free) { positions = it.toInt() }
        Choice(stringResource(R.string.ant_moves), "$turn", listOf("true" to stringResource(R.string.ant_i_turn), "false" to stringResource(R.string.ant_i_walk)), enabled = free) { turn = it == "true" }
    }
}

// ---- a test

@Composable
fun ColumnScope.TestView(radio: RadioState, s: AntennaState) {
    val t = s.test ?: return
    val context = LocalContext.current
    var settings by remember { mutableStateOf(false) }
    val r = remember(t) { results(t) }
    val shown = remember(t.id) { mutableStateMapOf<String, Int>().apply { t.runs.take(3).forEachIndexed { i, x -> put(x.id, i) } } }
    LaunchedEffect(t.runs.map { it.id }) {                  // a new antenna goes to the chart if there is a colour left
        shown.keys.filter { id -> t.runs.none { it.id == id } }.forEach(shown::remove)
        t.runs.lastOrNull()?.let { x -> if (x.points.isEmpty() && x.id !in shown) (0..2).firstOrNull { it !in shown.values }?.let { shown[x.id] = it } }
    }
    val simulated = simulations(t, s)
    Panes(0.24f, {
        Row(Modifier.fillMaxWidth().padding(end = 8.dp), verticalAlignment = Alignment.CenterVertically) {
            TextButton(Antennas::close) { Text("←", fontSize = 22.sp) }
            Column(Modifier.weight(1f)) {
                Text(t.name, fontSize = 16.sp, fontWeight = FontWeight.Bold, maxLines = 1)
                Small(listOfNotNull("${megahertz(t.hz, 8)} MHz", t.distance?.let { "${plain(it)} m" }, stringResource(R.string.ant_n_positions, t.positions)).joinToString(" · "))
            }
            TextButton({ settings = true }) { Text("⚙", fontSize = 20.sp) }
        }
        Live(radio)
    }, {
        Column(Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(12.dp, 8.dp), Arrangement.spacedBy(10.dp)) {
            s.notice?.let { Note("⚠ " + stringResource(it)) }
            Guide(s, t, radio)
            GainRow(t, radio)
            if (t.runs.isNotEmpty()) {
                RunResults(s, t, r, shown, simulated)
                for (x in r.runs) for (w in x.troubles) Note("⚠ ${x.run.name}: " + trouble(w, x))
                PatternCard(t, r, shown, simulated)
                Small(stringResource(R.string.ant_results_note))
                Action(stringResource(R.string.ant_share_csv)) { shareText(context, "${t.name}.csv", csv(t)) }
            }
        }
    }) { Spectrum(radio) }
    if (settings) TestSettings(t) { settings = false }
}

/** The level of the transmitter now. */
@Composable
private fun Live(radio: RadioState) {
    val m by Antennas.level.collectAsStateWithLifecycle()
    val db = m?.double("db")
    val running = radio.phase == Phase.RUNNING
    Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp).padding(bottom = 6.dp)) {
        Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween, Alignment.CenterVertically) {
            Text(if (!running) stringResource(R.string.ant_stopped) else if (db == null) stringResource(R.string.ant_no_signal) else "${fixed(db)} dB", fontSize = if (db == null) 17.sp else 26.sp, fontWeight = FontWeight.Bold,
                color = if (db == null) Dim else Accent)
            if (db != null) Small(stringResource(R.string.ant_over_noise, fixed(m?.double("snr_db") ?: 0.0, 0)))
        }
        Box(Modifier.fillMaxWidth().padding(top = 3.dp).height(6.dp).background(Grid, RoundedCornerShape(3.dp))) {
            val part = (((db ?: -100.0) + 100) / 100).toFloat().coerceIn(0f, 1f)
            Box(Modifier.fillMaxWidth(part).fillMaxHeight().background(if (m?.optBoolean("clipped") == true) BadColor else Accent, RoundedCornerShape(3.dp)))
        }
        if (m?.optBoolean("clipped") == true) Text("⚠ " + stringResource(R.string.ant_overloaded), Modifier.padding(top = 3.dp), color = BadColor, fontSize = 13.sp)
    }
}

@Composable
private fun GainRow(t: FieldTest, radio: RadioState) = Card(null) {
    Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        Text("${stringResource(R.string.gain)}: ${if (radio.gain < 0) stringResource(R.string.auto) else fixed(radio.gain / 10.0) + " dB"}", Modifier.weight(1f), fontSize = 14.sp)
        val at = radio.gains.indexOfLast { it <= radio.gain }
        if (!t.locked && radio.gains.isNotEmpty()) {
            Action("−", enabled = at > 0) { Radio.setGain(radio.gains[at - 1]) }
            Action("+", enabled = at < radio.gains.lastIndex) { Radio.setGain(radio.gains[at + 1]) }
        }
    }
    if (!t.locked) Action(stringResource(R.string.ant_set_gain), enabled = radio.phase == Phase.RUNNING) { Antennas.setGain() }
    Small(stringResource(if (t.locked) R.string.ant_gain_fixed else R.string.ant_gain_hint))
}

/** What to do now, one step at a time. */
@Composable
private fun Guide(s: AntennaState, t: FieldTest, radio: RadioState) {
    val r = s.measured ?: return NextAntenna(s, t)
    val at = s.next
    val note = when (at) { null -> null; CHECK -> stringResource(R.string.ant_final_check); else -> stringResource(R.string.ant_position_of, at + 1, t.positions) }
    Card(r.name, note = note) {
        if (at == null) {
            Text("✓ " + stringResource(R.string.ant_done) + if (t.runs.size < 2) " " + stringResource(R.string.ant_done_first) else "", fontSize = 16.sp)
            Button({ Antennas.choose(null) }, Modifier.fillMaxWidth().padding(top = 8.dp)) { Text(stringResource(R.string.ant_next_antenna), fontSize = 17.sp) }
        } else {
            val front = at == CHECK || at == 0
            val ask = when {
                at == CHECK -> stringResource(if (t.turn) R.string.ant_ask_again_turn else R.string.ant_ask_again_walk)
                at == 0 -> stringResource(if (t.turn) R.string.ant_ask_front_turn else R.string.ant_ask_front_walk)
                else -> stringResource(if (t.turn) R.string.ant_ask_turn else R.string.ant_ask_walk, degrees(t, at))
            }
            val why = when {
                at == CHECK -> stringResource(R.string.ant_why_check)
                at == 0 -> stringResource(R.string.ant_why_front)
                t.turn -> stringResource(R.string.ant_why_turn, plain(t.step))
                else -> stringResource(R.string.ant_why_walk, plain(t.step))
            }
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp), verticalAlignment = Alignment.CenterVertically) {
                Compass(t, r, if (front) 0 else at)
                Text(ask, Modifier.weight(1f), fontSize = 18.sp, lineHeight = 23.sp, fontWeight = FontWeight.Bold)
            }
            Small("$why ${stringResource(R.string.ant_step_away)}", Modifier.padding(vertical = 6.dp))
            Measure(s, radio)
            if (at == CHECK) Action(stringResource(R.string.ant_skip), Modifier.padding(top = 4.dp), color = Dim, enabled = !s.busy) { Antennas.skipCheck() }
        }
        if (t.positions > 1) FlowRow(Modifier.padding(top = 10.dp), Arrangement.spacedBy(5.dp), Arrangement.spacedBy(5.dp)) {
            for (k in 0 until t.positions) {
                val p = r.points[k]
                val color = if (p == null) Dim else if (p.below || p.clipped) Warn else GoodColor
                Text(degrees(t, k), Modifier.border(if (k == at) 2.dp else 1.dp, if (k == at) Accent else color.copy(alpha = 0.5f), RoundedCornerShape(12.dp)).clickable(!s.busy) { Antennas.repeat(k) }.padding(10.dp, 6.dp),
                    color = color, fontSize = 13.sp)
            }
        }
        if (t.positions > 1 && r.points.isNotEmpty()) Small(stringResource(R.string.ant_tap_repeat), Modifier.padding(top = 4.dp))
    }
}

@Composable
private fun Measure(s: AntennaState, radio: RadioState) {
    val wait = s.wait
    val going = s.busy || wait != null
    Button({ if (going) Antennas.cancel() else Antennas.measure() }, Modifier.fillMaxWidth().heightIn(min = 60.dp), enabled = going || radio.phase == Phase.RUNNING) {
        Text(if (s.busy) stringResource(R.string.ant_measuring) else if (wait != null) stringResource(R.string.ant_in_seconds, wait) else stringResource(R.string.measure), fontSize = 20.sp)
    }
    if (radio.phase != Phase.RUNNING) Small(stringResource(R.string.ant_no_receiver), Modifier.padding(top = 4.dp))
    if (s.busy) Progress()
    val seconds = stringResource(R.string.ant_seconds)
    Choice(stringResource(R.string.ant_wait), "${s.pause}", listOf(0, 3, 5, 10, 20).map { "$it" to seconds.format(it) }) { Antennas.setPause(it.toInt()) }
    Row(Modifier.fillMaxWidth().clickable { Antennas.setAuto(!s.auto) }, verticalAlignment = Alignment.CenterVertically) {
        Text(stringResource(R.string.ant_by_itself), Modifier.weight(1f), fontSize = 13.sp)
        Checkbox(s.auto, { Antennas.setAuto(it) })
    }
}

@Composable
private fun Progress() {
    val m by Antennas.level.collectAsStateWithLifecycle()
    Box(Modifier.fillMaxWidth().padding(top = 6.dp).height(6.dp).background(Grid, RoundedCornerShape(3.dp))) {
        Box(Modifier.fillMaxWidth((m?.double("progress") ?: 0.0).toFloat().coerceIn(0f, 1f)).fillMaxHeight().background(Accent, RoundedCornerShape(3.dp)))
    }
}

/** From above: the transmitter on top and the antenna turning, or the transmitter going around it. */
@Composable
private fun Compass(t: FieldTest, r: Run, at: Int) = Canvas(Modifier.size(130.dp)) {
    val u = size.width / 220
    fun to(deg: Double, q: Float) = Offset(center.x + q * u * sin(deg * PI / 180).toFloat(), center.y - q * u * cos(deg * PI / 180).toFloat())
    drawCircle(Grid, 78 * u, center, style = Stroke(1.5f * u))
    for (k in 0 until t.positions) if (k != at) drawCircle(if (k in r.points) GoodColor else Axis, 4.5f * u, to(k * t.step, 78f))
    val a = at * t.step
    val radio = if (t.turn) to(0.0, 98f) else to(a, 98f)
    rotate(if (t.turn) a.toFloat() else 0f) {
        fun line(x1: Int, y1: Int, x2: Int, y2: Int, c: Color, w: Float) = drawLine(c, Offset(center.x + x1 * u, center.y + y1 * u), Offset(center.x + x2 * u, center.y + y2 * u), w * u, StrokeCap.Round)
        for ((y, w) in listOf(-26 to 18, -6 to 14, 18 to 20)) line(-w, y, w, y, Color.White, 3f)
        line(0, 40, 0, -60, Accent, 5f)
        line(0, -64, -12, -48, Accent, 5f)
        line(0, -64, 12, -48, Accent, 5f)
    }
    if (t.turn) drawCircle(Accent, 6 * u, to(a, 78f))
    drawCircle(Warn, 10 * u, radio)
}

@Composable
private fun NextAntenna(s: AntennaState, t: FieldTest) = Card(stringResource(if (t.runs.isEmpty()) R.string.ant_first_antenna else R.string.ant_next_antenna)) {
    val first = t.runs.none { it.reference != null }
    val dipole = stringResource(R.string.ant_reference_dipole)
    var from by rememberSaveable(t.id, t.runs.size) { mutableStateOf("") }
    var name by rememberSaveable(t.id, t.runs.size) { mutableStateOf(if (t.runs.isEmpty()) dipole else "") }
    var known by rememberSaveable(t.id, t.runs.size) { mutableStateOf(first) }
    var gain by rememberSaveable(t.id, t.runs.size) { mutableStateOf("2.15") }
    val used = t.runs.map { it.antenna }.toSet()
    val g = number(gain)?.takeIf { it in -30.0..40.0 }
    if (s.antennas.isNotEmpty()) Choice(stringResource(R.string.ant_from_mine), from, listOf("" to stringResource(R.string.ant_not_listed)) + s.antennas.filter { it.id !in used }.map { it.id to it.name }) { id ->
        from = id
        s.antennas.find { it.id == id }?.let { name = it.name; known = false }
    }
    TextRow(stringResource(R.string.name), name) { name = it.take(60) }
    Row(Modifier.fillMaxWidth().clickable { known = !known }, verticalAlignment = Alignment.CenterVertically) {
        Checkbox(known, { known = it })
        Text(stringResource(R.string.ant_known_gain), Modifier.weight(1f), fontSize = 13.sp)
    }
    if (known) NumberRow(stringResource(R.string.ant_gain), gain, "dBi", low = -30.0, high = 40.0) { gain = it }
    Button({ Antennas.addRun(name.trim(), from.ifEmpty { null }, g.takeIf { known }) }, Modifier.fillMaxWidth().padding(top = 6.dp), enabled = name.isNotBlank() && (!known || g != null) && t.runs.size < 20) {
        Text(stringResource(R.string.ant_start_run))
    }
    if (t.runs.isNotEmpty()) Action(stringResource(R.string.cancel), color = Dim) { Antennas.choose(t.runs.last().id) }
    Small(stringResource(R.string.ant_reference_help), Modifier.padding(top = 6.dp))
}

// ---- results

/** The pattern of the design of an antenna, clockwise every 5° from its front. */
private class Simulated(val curve: List<Double>, val peak: Double, val beam: Double?, val frontBack: Double?)

@Composable
private fun simulations(t: FieldTest, s: AntennaState): Map<String, Simulated> {
    val out = remember(t.id) { mutableStateMapOf<String, Simulated>() }
    val designs = t.runs.mapNotNull { r -> s.antennas.find { it.id == r.antenna }?.design?.let { r.id to it } }
    LaunchedEffect(t.id, t.hz, designs) {
        out.clear()
        for ((id, d) in designs) {
            val r = withContext(Dispatchers.Default) { JSONObject(String(Native.antennaDesign(d.type, t.hz, d.lines(), false))) }
            val p = r.optJSONObject("pattern") ?: continue
            val az = p.getJSONArray("az").let { a -> List(a.length()) { a.getDouble(it) } }
            val step = p.getDouble("step")
            out[id] = Simulated(List(72) { k -> az[Math.floorMod(Math.round((r.getDouble("peak_az") - 5 * k) / step).toInt(), az.size)] }, az.max(), r.double("beam_az"), r.double("front_back_db"))
        }
    }
    return out
}

@Composable
private fun RunResults(s: AntennaState, t: FieldTest, all: TestResult, shown: MutableMap<String, Int>, simulated: Map<String, Simulated>) = Card(stringResource(R.string.ant_results),
    note = all.base?.let { stringResource(if (all.reference != null) R.string.ant_against_reference else R.string.ant_against, it.name) }) {
    var deleting by remember { mutableStateOf<Run?>(null) }
    val top = all.runs.mapNotNull { it.relative }.maxOrNull()
    for (x in all.runs) Column(Modifier.fillMaxWidth().padding(vertical = 5.dp).border(1.dp, if (x.run.id == s.run) Accent.copy(alpha = 0.6f) else Grid, RoundedCornerShape(8.dp)).padding(8.dp)) {
        val r = x.run
        val sim = simulated[r.id]
        val pattern = x.complete && t.positions > 1
        Row(verticalAlignment = Alignment.CenterVertically) {
            if (x.curve != null) Box(Modifier.padding(end = 8.dp).size(22.dp).background(shown[r.id]?.let { Hues[it] } ?: Color.Transparent, RoundedCornerShape(5.dp)).border(1.5.dp, Axis, RoundedCornerShape(5.dp)).clickable {
                if (shown.remove(r.id) == null) (0..2).firstOrNull { it !in shown.values }?.let { shown[r.id] = it }
            }, Alignment.Center) { if (r.id in shown) Text("✓", color = Plot, fontSize = 13.sp) }
            Column(Modifier.weight(1f)) {
                Text(r.name, fontSize = 15.sp, fontWeight = FontWeight.Bold)
                r.reference?.let { Small(stringResource(if (r.id == all.reference?.id) R.string.ant_reference else R.string.ant_known, plain(it))) }
                if (!x.complete) Small(stringResource(R.string.ant_points_done, r.points.size, t.positions))
            }
            Column(horizontalAlignment = Alignment.End) {
                val figure = x.gain?.let { "${fixed(it)} dBi" } ?: x.relative?.let { "${signed(it)} dB" }
                if (figure != null) Text(figure + if (x.relative == top && all.runs.size > 1) " ★" else "", fontSize = 18.sp, fontWeight = FontWeight.Bold, color = Accent)
                if (x.gain != null && x.relative != null && r.id != all.reference?.id) Small("${signed(x.relative)} dB")
                if (sim != null && x.complete) Small(stringResource(R.string.ant_sim, "${fixed(sim.peak)} dBi"))
            }
        }
        if (pattern) Row(Modifier.fillMaxWidth().padding(top = 6.dp), Arrangement.spacedBy(6.dp)) {
            @Composable fun part(name: Int, value: String, more: String? = null) = Column(Modifier.weight(1f)) {
                Text(stringResource(name), fontSize = 10.sp, lineHeight = 12.sp, color = Dim)
                Text(value, fontSize = 13.sp)
                if (more != null) Text(stringResource(R.string.ant_sim, more), fontSize = 10.sp, lineHeight = 12.sp, color = Dim)
            }
            part(R.string.ant_beam, if (x.omni) stringResource(R.string.ant_all_around) else x.beam?.let { "$it°" } ?: "?", sim?.beam?.let { "${fixed(it, 0)}°" })
            part(R.string.ant_front_back, x.frontBack?.let { (if (x.frontBackMin) "> " else "") + "${fixed(it, 0)} dB" } ?: "–", sim?.frontBack?.let { "${fixed(it, 0)} dB" })
            part(R.string.ant_variation, x.variation?.let { "${fixed(it)} dB" } ?: "–")
            part(R.string.ant_repeat, x.drift?.let { "${signed(it)} dB" } ?: "–")
        }
        FlowRow(Modifier.padding(top = 4.dp), Arrangement.spacedBy(6.dp)) {
            if (r.id != s.run) Action(stringResource(if (x.complete) R.string.ant_repeat_run else R.string.ant_go_on), enabled = !s.busy) { Antennas.choose(r.id) }
            val mine = s.antennas.find { it.id == r.antenna }
            if (x.gain != null && mine != null && r.id != all.reference?.id && mine.gain != x.gain) Action(stringResource(R.string.ant_keep_gain)) { Antennas.save(mine.copy(gain = x.gain)) }
            Action("✕", color = BadColor, enabled = !s.busy) { deleting = r }
        }
    }
    deleting?.let { r -> Confirm(stringResource(R.string.ant_delete_run, r.name), { deleting = null }) { Antennas.deleteRun(r.id) } }
}

@Composable
private fun trouble(w: Trouble, x: RunResult) = when (w) {
    Trouble.CLIPPED -> stringResource(R.string.ant_trouble_clipped)
    Trouble.DRIFT -> stringResource(R.string.ant_trouble_drift, signed(x.drift ?: 0.0))
    Trouble.MOVED -> stringResource(R.string.ant_trouble_moved)
    Trouble.SILENT -> stringResource(R.string.ant_trouble_silent)
    Trouble.NARROW -> stringResource(R.string.ant_trouble_narrow)
}

@Composable
private fun PatternCard(t: FieldTest, all: TestResult, shown: Map<String, Int>, simulated: Map<String, Simulated>) {
    var own by rememberSaveable { mutableStateOf(false) }
    val list = all.runs.filter { it.run.id in shown && it.curve != null }
    if (list.isEmpty()) return
    val absolute = all.reference != null
    val base = all.runs.find { it.run.id == all.base?.id }?.main
    fun shift(x: RunResult) = if (own) -x.curve!!.max() else if (base == null) 0.0 else (all.reference?.reference ?: 0.0) - base
    val word = stringResource(R.string.ant_simulated_design)
    val curves = list.flatMap { x ->
        val color = Hues[shown.getValue(x.run.id)]
        val y = x.curve!!.map { it + shift(x) }
        val dots = x.run.points.map { (i, p) -> Dot(t.angle(i), p.db + shift(x), p.below) }
        listOfNotNull(Curve(x.run.name, color, y, false, dots), simulated[x.run.id]?.let { m ->
            Curve("${x.run.name}, $word", color.copy(alpha = 0.8f), m.curve.map { it - m.peak + if (own) 0.0 else if (absolute) m.peak else y.max() }, true)
        })
    }
    val from = stringResource(R.string.ant_from_front)
    Card(stringResource(R.string.ant_pattern_above), note = if (list.any { x -> x.run.points.values.any { it.below } }) "○ " + stringResource(R.string.ant_hollow) else null) {
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FilterChip(!own, { own = false }, { Text(stringResource(R.string.ant_same_scale), fontSize = 13.sp) })
            FilterChip(own, { own = true }, { Text(stringResource(R.string.ant_own_scale), fontSize = 13.sp) })
        }
        PolarChart(curves, curves.maxOf { it.y.max() } - 0.06, false, if (own || !absolute) "dB" else "dBi", { from.format("$it") }, stringResource(R.string.ant_below_40), depth = 30.0)
    }
}
