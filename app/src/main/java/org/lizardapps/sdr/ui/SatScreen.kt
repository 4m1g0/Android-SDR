package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.PaddingValues
import android.graphics.BitmapFactory
import android.graphics.Paint
import android.graphics.Rect
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.LiveImage
import org.lizardapps.sdr.Pass
import org.lizardapps.sdr.Phase
import org.lizardapps.sdr.Problem
import org.lizardapps.sdr.R
import org.lizardapps.sdr.RadioState
import org.lizardapps.sdr.SatImage
import org.lizardapps.sdr.SatState
import org.lizardapps.sdr.Satellite
import org.lizardapps.sdr.Satellites
import org.lizardapps.sdr.Spot
import org.lizardapps.sdr.double
import org.lizardapps.sdr.text
import java.io.File
import java.text.DateFormat
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

private val MODES = listOf("lrpt" to "LRPT", "apt" to "APT", "sstv" to "SSTV")
private const val MAP = 0
private const val IMAGE = 1
private const val SPECTRUM = 2
private val Warning = Color(0xFFFFB74D)
private const val DAY = 86_400_000.0

private val COLORS = listOf(0xFF6AD1A0, 0xFFC792EA, 0xFFFFCB6B, 0xFFF78C6C, 0xFF82AAFF, 0xFFFF8FA3)
private fun SatState.color(number: Int) = COLORS[satellites.indexOfFirst { it.number == number }.coerceAtLeast(0) % COLORS.size].toInt()

private fun length(ms: Long): String {
    val s = max(0, ms / 1000)
    return if (s >= 3600) "%d:%02d:%02d".format(s / 3600, s / 60 % 60, s % 60) else "%d:%02d".format(s / 60, s % 60)
}

private fun hour(t: Long): String = DateFormat.getTimeInstance(DateFormat.SHORT).format(Date(t))
/** With the day of the week, if it is not today. */
private fun moment(t: Long): String {
    val day = SimpleDateFormat("yyyyMMdd", Locale.US)
    return if (day.format(Date(t)) == day.format(Date())) hour(t) else SimpleDateFormat("EEE", Locale.getDefault()).format(Date(t)) + " " + hour(t)
}

@Composable
fun ColumnScope.SatScreen(radio: RadioState, onUsb: () -> Unit) {
    val s by Satellites.state.collectAsStateWithLifecycle()
    val home by Feeds.home.collectAsStateWithLifecycle()
    var view by rememberSaveable { mutableIntStateOf(MAP) }
    var tab by rememberSaveable { mutableIntStateOf(0) }
    var shown by remember { mutableStateOf<SatImage?>(null) }
    var looked by remember { mutableStateOf<Pass?>(null) }              // chosen in the list: the map goes there
    LaunchedEffect(s.live?.id) { if (s.live != null && view == SPECTRUM) view = IMAGE }
    val look = { p: Pass -> tab = 0; looked = p; Satellites.choose(p) }
    val listen = { x: Satellite ->
        Satellites.listen(x)
        if (view == MAP) view = SPECTRUM
        if (radio.phase == Phase.IDLE) onUsb()
    }

    Panes(0.52f, {
        Views(view, s.live != null) { view = it }
        NextPass(s, look)
        if (view == SPECTRUM) Dial(radio)
        if (view != MAP) Reception(s)
        if (radio.phase == Phase.IDLE && radio.error == null && radio.message != R.string.idle) Text(stringResource(radio.message), Modifier.padding(horizontal = 16.dp), fontSize = 13.sp, color = Warning)
    }, {
        ChipRow {
            for ((i, title) in listOf(stringResource(R.string.passes), stringResource(R.string.app_sat), stringResource(R.string.images) + " ${s.images.size}").withIndex()) SmallChip(title, tab == i) { tab = i }
        }
        if (tab != 2) s.problem?.let { ProblemLine(it) }
        when {
            tab == 1 -> SatelliteList(s, home, Modifier.weight(1f))
            tab == 2 -> Gallery(s.images, Modifier.weight(1f)) { shown = it }
            s.chosen != null -> Details(s, home != null, look, listen, Modifier.weight(1f))
            home == null -> NeedPosition(Modifier.weight(1f))
            else -> Passes(s, look, Modifier.weight(1f))
        }
    }) {
        // The place of the map outlives the visits to the image and to the spectrum.
        val camera = remember { arrayOfNulls<DoubleArray>(1) }
        when (view) {
            MAP -> SatMap(s, home, looked, camera) { looked = null; tab = 0; Satellites.choose(it) }
            IMAGE -> s.live?.let { LivePicture(it) } ?: LastPicture(s) { shown = it }
            else -> Spectrum(radio)
        }
    }
    shown?.let { ImageDialog(it) { shown = null } }
}

/** Map, image or spectrum: what is in the big part of the screen. */
@Composable
private fun Views(view: Int, live: Boolean, onChange: (Int) -> Unit) =
    Row(Modifier.fillMaxWidth().padding(8.dp, 4.dp).background(Color(0xFF1B2740), RoundedCornerShape(10.dp)).padding(3.dp)) {
        for ((i, title) in listOf("🗺️ " + stringResource(R.string.sat_map), "🖼️ " + stringResource(R.string.image), "📈 " + stringResource(R.string.sat_spectrum)).withIndex())
            Text(if (i == IMAGE && live) "$title ●" else title, Modifier.weight(1f).background(if (i == view) Accent else Color.Transparent, RoundedCornerShape(8.dp))
                .selectable(i == view, role = Role.Tab) { onChange(i) }.testTag("view$i").padding(vertical = 9.dp), if (i == view) Color(0xFF05070F) else if (i == IMAGE && live) Accent else Color.White,
                fontSize = 13.sp, fontWeight = FontWeight.Bold, textAlign = TextAlign.Center, maxLines = 1)
    }

/** The pass of now, or how long until the next one. */
@Composable
private fun NextPass(s: SatState, look: (Pass) -> Unit) {
    val now by Satellites.now.collectAsStateWithLifecycle()
    val p = s.passes.firstOrNull { it.end > now.time } ?: return
    val up = p.start <= now.time
    Text(if (up) stringResource(R.string.sat_passing, p.satellite.name, length(p.end - now.time), p.top) else stringResource(R.string.sat_next, p.satellite.name, length(p.start - now.time), p.top),
        Modifier.fillMaxWidth().clickable { look(p) }.padding(16.dp, 3.dp), if (up) Accent else Color.LightGray, fontSize = 13.sp, maxLines = 2)
}

/** What is decoded and how it goes. */
@Composable
private fun Reception(s: SatState) {
    val now by Satellites.now.collectAsStateWithLifecycle()
    var open by remember { mutableStateOf(false) }
    ChipRow {
        Text(stringResource(R.string.sat_format), fontSize = 12.sp, color = Dim)
        for ((id, title) in MODES) SmallChip(title, s.mode == id) { Satellites.setMode(id) }
        if (s.mode == "sstv") Box {
            SmallChip((if (s.sstvMode == "auto") stringResource(R.string.sat_any_mode) else s.sstvMode) + " ▾", s.sstvMode != "auto") { open = true }
            DropdownMenu(open, { open = false }) {
                for (m in Satellites.SSTV_MODES) DropdownMenuItem({ Text(if (m == "auto") stringResource(R.string.sat_any_mode) else m) }, { Satellites.setSstvMode(m); open = false })
            }
        }
        if (s.live != null) OutlinedButton(Satellites::finish, Modifier.height(34.dp), contentPadding = PaddingValues(12.dp, 0.dp)) { Text(stringResource(R.string.finish_image), fontSize = 13.sp) }
    }
    val m = s.status
    val quality = listOfNotNull(m?.text("text"), m?.double("snr_db")?.let { "%.0f dB".format(it) }, m?.optInt("frames_ok")?.takeIf { it > 0 }?.let { "$it ✓" }).joinToString("  ")
    if (quality.isNotEmpty()) Text(quality, Modifier.padding(horizontal = 16.dp), if (m?.optBoolean("locked") == true) Accent else Color.LightGray, fontSize = 13.sp)
    val at = now.spots.find { it.number == s.satellite?.number }
    if (s.satellite != null && at != null) Row(Modifier.fillMaxWidth().padding(start = 16.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(stringResource(R.string.sat_position, s.satellite.name, at.azimuth, at.elevation, now.doppler / 1000), Modifier.weight(1f), fontSize = 13.sp)
        TextButton(Satellites::stopFollowing) { Text(stringResource(R.string.sat_stop_short), fontSize = 12.sp) }
    }
}

// ---- map

private fun Int.alpha(a: Double) = this and 0xFFFFFF or ((a * 255).toInt() shl 24)
private fun Spot.place() = lat to lon

/** Where each satellite has been (dashed) and will go; thick, with the time that it begins, where it is over the horizon of the receiver. */
internal fun orbitLines(s: SatState, t: Long): Pair<List<MapPath>, List<MapMark>> {
    val paths = ArrayList<MapPath>()
    val marks = ArrayList<MapMark>()
    for ((number, track) in s.tracks) {
        val color = s.color(number)
        val chosen = number == s.chosen
        val strong = if (s.chosen == null || chosen) 1.0 else 0.35
        val past = track.filter { it.time <= t }
        paths.add(MapPath(past.map { it.place() }, color.alpha(0.5 * strong), 1.2f, dashed = true))
        val future = listOfNotNull(past.lastOrNull()) + track.filter { it.time > t }
        var i = 0
        while (i < future.size - 1) {
            val up = future[i].elevation > 0
            var j = i + 1
            while (j < future.size - 1 && (future[j].elevation > 0) == up) j++
            paths.add(MapPath(future.subList(i, j + 1).map { it.place() }, color.alpha((if (up) 0.95 else 0.6) * strong), if (up) 3.5f else if (chosen) 2f else 1.4f))
            if (up && strong == 1.0) marks.add(MapMark(null, future[i].lat, future[i].lon, color, hour(future[i].time)))
            i = j
        }
    }
    if (s.path.isNotEmpty()) paths.add(MapPath(s.path.map { it.place() }, 0xE0FFB84D.toInt(), 4.5f))
    return paths to marks
}

@Composable
private fun SatMap(s: SatState, home: Pair<Double, Double>?, looked: Pass?, camera: Array<DoubleArray?>, onSelect: (Int?) -> Unit) = Box(Modifier.clipToBounds()) {
    val now by Satellites.now.collectAsStateWithLifecycle()
    val (paths, starts) = remember(s.tracks, s.chosen, s.path) { orbitLines(s, System.currentTimeMillis()) }
    val focus = remember(looked, s.path.isEmpty()) { if (looked == null || s.path.isEmpty()) null else s.path.map { it.place() } }
    val map = remember { arrayOfNulls<MapView>(1) }
    var place by remember { mutableStateOf<Pair<Double, Double>?>(null) }
    val names = s.satellites.associate { it.number to it.name }
    AndroidView({ c ->
        MapView(c).also { v ->
            map[0] = v
            v.globe = true
            v.home = home
            v.focus = focus
            v.camera = camera[0]
            v.onLongPress = { la, lo -> place = la to lo }
        }
    }, Modifier.fillMaxSize(), onRelease = { camera[0] = it.camera }) {
        it.onSelect = { id -> onSelect(id?.toInt()) }
        it.home = home
        it.focus = focus
        it.selected = s.chosen?.toString()
        it.paths = paths + now.spots.filter { p -> s.chosen == null || p.number == s.chosen }.map { p -> MapPath.footprint(p.lat, p.lon, p.altitude, s.color(p.number).alpha(0.7)) }
        it.marks = starts + now.spots.map { p -> MapMark("${p.number}", p.lat, p.lon, s.color(p.number), names[p.number].orEmpty()) }
    }
    val back = Colors.surface.copy(alpha = 0.8f)
    Row(Modifier.fillMaxWidth().padding(6.dp), Arrangement.SpaceBetween) {
        PositionButton(Modifier.background(back, RoundedCornerShape(8.dp)))
        TextButton({ map[0]?.fit() }, Modifier.background(back, RoundedCornerShape(8.dp))) { Text("🌍 " + stringResource(R.string.sat_whole), fontSize = 13.sp) }
    }
    val note = when {
        now.time > 0 && now.spots.isEmpty() -> s.problem?.let { problem(it) } ?: stringResource(if (s.satellites.none { it.enabled }) R.string.sat_none_on else R.string.sat_downloading)
        home == null -> stringResource(R.string.sat_hold_map)
        else -> null
    }
    if (note != null) Text(note, Modifier.align(Alignment.BottomCenter).padding(12.dp, 24.dp).background(back, RoundedCornerShape(8.dp)).padding(10.dp, 6.dp), fontSize = 13.sp, textAlign = TextAlign.Center)
    place?.let { (la, lo) ->
        AlertDialog({ place = null }, confirmButton = { TextButton({ Feeds.setHome(la, lo); place = null }) { Text(stringResource(R.string.accept)) } },
            dismissButton = { TextButton({ place = null }) { Text(stringResource(R.string.cancel)) } },
            text = { Text(stringResource(R.string.set_home, String.format(Locale.US, "%.4f, %.4f", la, lo))) })
    }
}

// ---- passes

@Composable
private fun problem(p: Problem) = stringResource(p.text, *p.args.toTypedArray())

@Composable
private fun ProblemLine(p: Problem) = Row(Modifier.fillMaxWidth().background(Colors.surface).padding(start = 12.dp), verticalAlignment = Alignment.CenterVertically) {
    Text(problem(p), Modifier.weight(1f), Warning, fontSize = 12.sp)
    TextButton(Satellites::forgetProblem) { Text("×", fontSize = 18.sp) }
}

@Composable
private fun NeedPosition(modifier: Modifier) = Column(modifier.verticalScroll(rememberScrollState()).padding(16.dp, 4.dp)) {
    Text(stringResource(R.string.need_position), fontSize = 14.sp)
    Text(stringResource(R.string.sat_hold_map), Modifier.padding(top = 4.dp), Color.LightGray, fontSize = 13.sp)
    PositionButtons()
}

@Composable
private fun PositionButtons() = FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
    var typing by remember { mutableStateOf(false) }
    PositionButton(Modifier)
    TextButton({ typing = true }) { Text(stringResource(R.string.sat_type_position), fontSize = 12.sp) }
    if (typing) InputDialog(stringResource(R.string.sat_coordinates), "40.4168, -3.7038", KeyboardType.Text, { t ->
        t.trim().split(Regex("[,;\\s]+")).mapNotNull { it.toDoubleOrNull() }.takeIf { it.size == 2 && abs(it[0]) <= 90 && abs(it[1]) <= 180 }
    }, { typing = false }) { Feeds.setHome(it[0], it[1]) }
}

@Composable
private fun <T : Any> InputDialog(title: String, example: String, keyboard: KeyboardType, parse: (String) -> T?, close: () -> Unit, accept: (T) -> Unit) {
    var text by rememberSaveable { mutableStateOf("") }
    val value = parse(text)
    AlertDialog(close, confirmButton = { TextButton({ value?.let(accept); close() }, enabled = value != null) { Text(stringResource(R.string.accept)) } },
        dismissButton = { TextButton(close) { Text(stringResource(R.string.cancel)) } }, title = { Text(title, fontSize = 18.sp) },
        text = { OutlinedTextField(text, { text = it }, singleLine = true, placeholder = { Text(example) }, keyboardOptions = KeyboardOptions(keyboardType = keyboard)) })
}

@Composable
private fun Passes(s: SatState, look: (Pass) -> Unit, modifier: Modifier) {
    val now by Satellites.now.collectAsStateWithLifecycle()
    LazyColumn(modifier.fillMaxWidth()) {
        val list = s.passes.filter { it.end > now.time }
        if (list.isEmpty()) item {
            Text(stringResource(if (!s.calculated || s.loading) R.string.loading_orbits else if (s.satellites.none(Satellites::hasOrbit)) R.string.no_orbits else R.string.no_passes), Modifier.padding(16.dp), color = Color.Gray)
        }
        items(list) { PassRow(it, s, now.time, true, look) }
        if (s.orbitsTime > 0) item { Text(stringResource(R.string.orbits_of, moment(s.orbitsTime)), Modifier.padding(12.dp), fontSize = 11.sp, color = Color.Gray) }
    }
}

@Composable
private fun PassRow(p: Pass, s: SatState, now: Long, named: Boolean, look: (Pass) -> Unit) =
    Row(Modifier.fillMaxWidth().clickable { look(p) }.background(if (p == s.pass) Colors.surface else Color.Transparent).padding(12.dp, 7.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        Text("●", color = Color(s.color(p.satellite.number)))
        val up = p.start <= now
        Column(Modifier.weight(1f)) {
            if (named) Text(p.satellite.name + if (s.auto && p.top >= s.autoElevation) "  ⏺" else "", fontWeight = FontWeight.Bold, color = if (up) Accent else Color.White, maxLines = 1)
            Text("${moment(p.start)} – ${hour(p.end)}", fontSize = 13.sp, color = if (up) Accent else Color.LightGray)
        }
        Column(horizontalAlignment = Alignment.End) {
            Text("%.0f°".format(p.top), fontWeight = FontWeight.Bold, color = if (p.top >= 40) Color(0xFF3DDC97) else if (p.top >= 20) Color.White else Color.Gray)
            Text(length(p.end - p.start), fontSize = 12.sp, color = Color.Gray)
        }
    }

/** The chosen satellite: where it is, its pass, and how to receive it. */
@Composable
private fun Details(s: SatState, placed: Boolean, look: (Pass) -> Unit, listen: (Satellite) -> Unit, modifier: Modifier) {
    BackHandler { Satellites.choose(null) }
    val now by Satellites.now.collectAsStateWithLifecycle()
    val x = s.satellites.find { it.number == s.chosen } ?: return
    val at = now.spots.find { it.number == x.number }
    val p = s.pass
    Column(modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(horizontal = 12.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("●", color = Color(s.color(x.number)))
            Text(x.name, Modifier.weight(1f).padding(start = 8.dp), fontWeight = FontWeight.Bold)
            TextButton({ Satellites.choose(null) }) { Text("‹ " + stringResource(R.string.passes), fontSize = 13.sp) }
        }
        if (p != null) {
            Text(stringResource(R.string.sat_rises, moment(p.start), p.from) + "  ·  " + stringResource(R.string.sat_sets, hour(p.end), p.to) + "  ·  " + stringResource(R.string.sat_top, p.top), fontSize = 13.sp)
            Text(if (p.start > now.time) stringResource(R.string.sat_begins_in, length(p.start - now.time)) else stringResource(R.string.sat_ends_in, length(p.end - now.time)), color = Accent, fontSize = 13.sp)
        } else if (placed) Text(stringResource(R.string.no_passes), fontSize = 13.sp, color = Color.Gray)
        Row(Modifier.padding(vertical = 6.dp), Arrangement.spacedBy(12.dp), Alignment.CenterVertically) {
            if (placed) Sky(p, s, now.spots)
            Column(Modifier.weight(1f)) {
                if (at == null) Text(stringResource(R.string.sat_no_orbit), fontSize = 13.sp, color = Warning)
                else if (placed) {
                    val shift = at.doppler(x.frequency)
                    Value(R.string.sat_azimuth, "%.0f°".format(at.azimuth))
                    Value(R.string.sat_elevation, "%.1f°".format(at.elevation))
                    Value(R.string.sat_range, "%.0f km".format(at.range))
                    Value(R.string.sat_doppler, "%+.0f Hz".format(shift))
                    Value(R.string.sat_tune, if (at.elevation > 0) mhz(x.frequency + shift) + " MHz" else stringResource(R.string.sat_below))
                }
                if (at != null) {
                    Value(R.string.sat_altitude, "%.0f km".format(at.altitude))
                    if (!placed) Value(R.string.sat_over, "%.1f, %.1f".format(Locale.US, at.lat, at.lon))
                }
            }
        }
        if (p != null && s.path.isNotEmpty()) DopplerCurve(p, x.frequency, s.path, now.time)
        Frequencies(x)
        val following = s.satellite?.number == x.number
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            if (!following) Button({ listen(x) }) { Text(stringResource(if (at != null && at.elevation > 0) R.string.sat_listen else R.string.sat_wait)) }
            else OutlinedButton(Satellites::stopFollowing) { Text(stringResource(R.string.sat_stop_following)) }
        }
        if (following) Text(stringResource(R.string.sat_following), fontSize = 12.sp, color = Accent)
        if (!placed) Text(stringResource(R.string.need_position), Modifier.padding(top = 4.dp), Warning, fontSize = 13.sp)
        if (!placed) PositionButtons()
        if (p != null) Text(stringResource(advice(x.frequency, p.top)), Modifier.padding(top = 4.dp), Color.LightGray, fontSize = 12.sp)
        Text(stringResource(note(x)), Modifier.padding(top = 4.dp), if (x.status == "active") Color.LightGray else Warning, fontSize = 12.sp)
        if (at != null) Age(at, now.time)
        val others = s.passes.filter { it.satellite.number == x.number && it.end > now.time }
        if (others.size > 1) for (o in others) PassRow(o, s, now.time, false, look)
    }
}

@Composable
private fun Value(name: Int, value: String) = Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) {
    Text(stringResource(name), fontSize = 12.sp, color = Color.Gray)
    Text(value, fontSize = 13.sp, fontFamily = FontFamily.Monospace, textAlign = TextAlign.End)
}

@Composable
private fun Age(at: Spot, now: Long) {
    val days = (now - at.epoch) / DAY
    Text(stringResource(if (days > 7) R.string.sat_age_old else R.string.sat_age, days), Modifier.padding(top = 4.dp), if (days > 7) Warning else Color.Gray, fontSize = 12.sp)
}

/** The antenna that suits a pass: around 137 MHz they transmit with circular polarization. */
private fun advice(hz: Double, top: Double) = if (hz < 140e6) when {
    top >= 60 -> R.string.sat_advice_137_high
    top >= 35 -> R.string.sat_advice_137_good
    top >= 20 -> R.string.sat_advice_137_medium
    else -> R.string.sat_advice_137_low
} else when {
    top >= 50 -> R.string.sat_advice_145_high
    top >= 20 -> R.string.sat_advice_145_medium
    else -> R.string.sat_advice_145_low
}

private fun note(x: Satellite) = when (x.status) { "active" -> R.string.sat_note_meteor; "events" -> R.string.sat_note_iss; else -> R.string.sat_note_noaa }

/** The sky seen from below: north up, the horizon is the circle. The pass from where it rises (green) to where it sets (red), and what is up now. */
@Composable
private fun Sky(p: Pass?, s: SatState, spots: List<Spot>) {
    val letters = stringResource(R.string.sat_compass).split(" ")
    val paint = remember { Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFC0C8D4.toInt(); textAlign = Paint.Align.CENTER } }
    Canvas(Modifier.size(136.dp)) {
        paint.textSize = 11.sp.toPx()
        val r = size.width / 2 - 13.dp.toPx()
        val grid = Color.White.copy(alpha = 0.2f)
        for (i in 1..3) drawCircle(grid, r * i / 3, center, style = Stroke(1.5f))
        drawLine(grid, Offset(center.x, center.y - r), Offset(center.x, center.y + r))
        drawLine(grid, Offset(center.x - r, center.y), Offset(center.x + r, center.y))
        for ((i, l) in letters.withIndex()) at(i * 90.0, 0.0, r + 7.dp.toPx()).let { drawIntoCanvas { c -> c.nativeCanvas.drawText(l, it.x, it.y + 4.dp.toPx(), paint) } }
        val pts = p?.track.orEmpty().map { (az, el) -> at(az, el, r) }
        for (i in 1 until pts.size) drawLine(Color(0xFFFFB84D), pts[i - 1], pts[i], 2.dp.toPx())
        pts.firstOrNull()?.let { drawCircle(Color(0xFF3DDC97), 3.5.dp.toPx(), it) }
        pts.lastOrNull()?.let { drawCircle(Color(0xFFFF6B6B), 3.5.dp.toPx(), it) }
        for (x in spots) if (x.elevation > 0) {
            val o = at(x.azimuth, x.elevation, r)
            drawCircle(Color(s.color(x.number)), 5.dp.toPx(), o)
            if (x.number == s.chosen) drawCircle(Color.White, 6.5.dp.toPx(), o, style = Stroke(1.5.dp.toPx()))
        }
    }
}

private fun DrawScope.at(azimuth: Double, elevation: Double, radius: Float): Offset {
    val d = radius * (90 - max(0.0, elevation)) / 90
    return Offset(center.x + (d * sin(azimuth * PI / 180)).toFloat(), center.y - (d * cos(azimuth * PI / 180)).toFloat())
}

/** The shift of the frequency along the pass, and now. */
@Composable
private fun DopplerCurve(p: Pass, hz: Double, path: List<Spot>, now: Long) {
    val curve = remember(path, hz) { path.filter { it.time in p.start..p.end }.map { it.time to it.doppler(hz) } }
    if (curve.size < 2) return
    val top = max(500.0, curve.maxOf { abs(it.second) })
    val paint = remember { Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF9AA7B8.toInt() } }
    Canvas(Modifier.fillMaxWidth().height(64.dp).padding(vertical = 4.dp)) {
        fun at(t: Long, v: Double) = Offset(((t - p.start).toDouble() / (p.end - p.start) * size.width).toFloat(), (size.height / 2 * (1 - v / top * 0.9)).toFloat())
        drawRect(Color(0xFF101A2C))
        drawLine(Color.White.copy(alpha = 0.2f), Offset(0f, size.height / 2), Offset(size.width, size.height / 2))
        for (i in 1 until curve.size) drawLine(Accent, at(curve[i - 1].first, curve[i - 1].second), at(curve[i].first, curve[i].second), 2.dp.toPx())
        if (now in p.start..p.end) at(now, 0.0).x.let { drawLine(Color(0xFFFFB84D), Offset(it, 0f), Offset(it, size.height), 1.5.dp.toPx()) }
        paint.textSize = 10.sp.toPx()
        drawIntoCanvas {
            val high = "+%.1f kHz".format(top / 1000)
            it.nativeCanvas.drawText(high, size.width - paint.measureText(high) - 4.dp.toPx(), 11.dp.toPx(), paint)
            it.nativeCanvas.drawText("−%.1f kHz".format(top / 1000), 4.dp.toPx(), size.height - 4.dp.toPx(), paint)
        }
    }
}

/** The frequencies of a satellite and another that the user writes. */
@Composable
private fun Frequencies(x: Satellite) {
    var typing by remember { mutableStateOf(false) }
    val own = x.frequency.takeIf { it !in x.frequencies }
    ChipRow(Modifier.offset(x = (-12).dp), title = stringResource(R.string.sat_frequency)) {
        for (f in x.frequencies + listOfNotNull(own)) SmallChip(mhz(f, if (f % 1000 == 0.0) 3 else 4) + " MHz", x.frequency == f) { Satellites.change(x.copy(frequency = f)) }
        OutlinedButton({ typing = true }, Modifier.height(34.dp), contentPadding = PaddingValues(12.dp, 0.dp)) { Text(stringResource(R.string.sat_other_frequency), fontSize = 13.sp) }
    }
    if (typing) InputDialog(stringResource(R.string.frequency), "137.9", KeyboardType.Decimal, { t -> t.replace(',', '.').toDoubleOrNull()?.times(1e6)?.takeIf { it in 100e6..2.2e9 } },
        { typing = false }) { Satellites.change(x.copy(frequency = it)) }
}

// ---- satellites and options

@Composable
private fun SatelliteList(s: SatState, home: Pair<Double, Double>?, modifier: Modifier) {
    val now by Satellites.now.collectAsStateWithLifecycle()
    var pasting by rememberSaveable { mutableStateOf(false) }
    LazyColumn(modifier.fillMaxWidth()) {
        items(s.satellites, key = { it.number }) { x -> SatelliteRow(x, Color(s.color(x.number)), now.spots.find { it.number == x.number }, now.time) }
        item {
            val position = home?.let { String.format(Locale.US, "%.4f, %.4f", it.first, it.second) } ?: stringResource(R.string.need_position)
            val automatic = if (s.auto) stringResource(R.string.sat_summary_auto, s.autoElevation) else stringResource(R.string.sat_summary_manual)
            MoreOptions("sat", stringResource(R.string.sat_summary, s.minElevation, automatic, position), Modifier.padding(12.dp, 6.dp)) {
                Text(stringResource(R.string.sat_orbits), Modifier.padding(top = 8.dp), fontWeight = FontWeight.Bold)
                Text(if (s.orbitsTime > 0) stringResource(R.string.orbits_of, moment(s.orbitsTime)) else stringResource(R.string.sat_no_orbit), fontSize = 12.sp, color = Color.LightGray)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton({ Satellites.update() }, enabled = !s.loading) { Text(stringResource(if (s.loading) R.string.sat_downloading else R.string.sat_update), fontSize = 13.sp) }
                    OutlinedButton({ pasting = true }) { Text(stringResource(R.string.sat_paste), fontSize = 13.sp) }
                }
                Text(stringResource(R.string.sat_limit), fontSize = 11.sp, color = Color.Gray)

                Text(stringResource(R.string.sat_min_elevation), Modifier.padding(top = 10.dp), fontWeight = FontWeight.Bold)
                Degrees(listOf(0, 10, 20, 30, 45), s.minElevation, Satellites::setMinElevation)

                Row(Modifier.fillMaxWidth().padding(top = 10.dp), Arrangement.SpaceBetween, Alignment.CenterVertically) {
                    Text(stringResource(R.string.sat_auto), Modifier.weight(1f), fontWeight = FontWeight.Bold)
                    Switch(s.auto, { Satellites.setAuto(it) })
                }
                Text(stringResource(R.string.sat_auto_help), fontSize = 12.sp, color = Color.LightGray)
                if (s.auto) Degrees(listOf(10, 25, 40, 60), s.autoElevation) { Satellites.setAuto(true, it) }

                Text(stringResource(R.string.my_position), Modifier.padding(top = 10.dp), fontWeight = FontWeight.Bold)
                Text(position, fontSize = 13.sp)
                PositionButtons()
            }
        }
    }
    if (pasting) PasteDialog { pasting = false }
}

@Composable
private fun Degrees(list: List<Int>, value: Int, onChange: (Int) -> Unit) = ChipRow(Modifier.offset(x = (-12).dp)) {
    for (d in list) SmallChip("$d°", value == d) { onChange(d) }
}

@Composable
private fun SatelliteRow(x: Satellite, color: Color, at: Spot?, now: Long) = Column(Modifier.fillMaxWidth().padding(12.dp, 4.dp)) {
    Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        Text("●", color = if (x.enabled) color else Color.DarkGray)
        Column(Modifier.weight(1f)) {
            Text(x.name, fontWeight = FontWeight.Bold)
            Text("${x.number} · " + stringResource(when (x.status) { "active" -> R.string.sat_active; "events" -> R.string.sat_events; else -> R.string.sat_decommissioned }), fontSize = 12.sp,
                color = if (x.status == "active") Color(0xFF3DDC97) else Warning)
        }
        Switch(x.enabled, { Satellites.change(x.copy(enabled = it)) })
    }
    if (x.enabled) {
        Frequencies(x)
        ChipRow(Modifier.offset(x = (-12).dp), title = stringResource(R.string.sat_format)) {
            for ((id, title) in MODES) SmallChip(title, x.mode == id) { Satellites.change(x.copy(mode = id)) }
        }
        if (at != null) Age(at, now) else Text(stringResource(R.string.sat_no_orbit), fontSize = 12.sp, color = Warning)
    }
    Text(stringResource(note(x)), fontSize = 12.sp, color = Color.LightGray)
}

/** Orbits got elsewhere: pasted, or in a file. */
@Composable
private fun PasteDialog(close: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var text by rememberSaveable { mutableStateOf("") }
    val file = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) scope.launch {
            text = withContext(Dispatchers.IO) { runCatching { context.contentResolver.openInputStream(uri)!!.use { String(it.readBytes()) } }.getOrDefault("") }
        }
    }
    AlertDialog(close, confirmButton = { TextButton({ Satellites.paste(text); close() }, enabled = text.isNotBlank()) { Text(stringResource(R.string.accept)) } },
        dismissButton = { TextButton(close) { Text(stringResource(R.string.cancel)) } }, title = { Text(stringResource(R.string.sat_paste), fontSize = 18.sp) },
        text = {
            Column {
                Text(stringResource(R.string.sat_paste_help), fontSize = 13.sp)
                OutlinedTextField(text, { text = it }, Modifier.fillMaxWidth(), placeholder = { Text("ISS (ZARYA)\n1 25544U 98067A …\n2 25544  51.6400 …", fontSize = 11.sp) }, minLines = 4, maxLines = 6)
                TextButton({ file.launch(arrayOf("*/*")) }) { Text(stringResource(R.string.sat_open_file), fontSize = 13.sp) }
            }
        })
}

// ---- images

/** The last lines, as wide as the screen. */
@Composable
private fun LivePicture(live: LiveImage) = Canvas(Modifier.fillMaxSize().background(Color.Black)) {
    val b = live.bitmap
    val scale = size.width / b.width
    val rows = min(live.rows, (size.height / scale).toInt())
    drawIntoCanvas { it.nativeCanvas.drawBitmap(b, Rect(0, live.rows - rows, b.width, live.rows), Rect(0, 0, size.width.toInt(), (rows * scale).toInt()), null) }
}

@Composable
private fun bitmap(f: File, width: Int): ImageBitmap? {
    val b by produceState<ImageBitmap?>(null, f) {
        value = withContext(Dispatchers.IO) {
            val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(f.path, o)
            BitmapFactory.decodeFile(f.path, BitmapFactory.Options().apply { inSampleSize = max(1, max(o.outWidth / width, o.outHeight / 6000)) })?.asImageBitmap()
        }
    }
    return b
}

/** When nothing is being received: the last image, if there is one. */
@Composable
private fun LastPicture(s: SatState, show: (SatImage) -> Unit) = Box(Modifier.fillMaxSize().background(Color.Black), Alignment.Center) {
    val i = s.images.firstOrNull()
    if (i != null) bitmap(i.file, 1000)?.let { Image(it, null, Modifier.fillMaxSize().clickable { show(i) }) }
    Text(stringResource(R.string.sat_no_live) + if (i != null) "\n" + stringResource(R.string.sat_last, about(i)) else "",
        Modifier.align(if (i == null) Alignment.Center else Alignment.BottomCenter).padding(12.dp).background(Color(0xB0000000), RoundedCornerShape(8.dp)).padding(8.dp, 4.dp), Color.LightGray, fontSize = 12.sp,
        textAlign = TextAlign.Center)
}

@Composable
private fun about(i: SatImage) = listOfNotNull(i.satellite, i.title, DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT).format(Date(i.time))).joinToString(" · ")

@Composable
private fun Gallery(images: List<SatImage>, modifier: Modifier, show: (SatImage) -> Unit) {
    val day = remember { DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT) }
    LazyColumn(modifier.fillMaxWidth()) {
        if (images.isEmpty()) item { Text(stringResource(R.string.no_images), Modifier.padding(16.dp), color = Color.Gray) }
        items(images, key = { it.file.name }) { i ->
            Row(Modifier.fillMaxWidth().clickable { show(i) }.padding(12.dp, 4.dp), verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.size(72.dp, 54.dp)) { bitmap(i.file, 200)?.let { Image(it, null, Modifier.fillMaxSize()) } }
                Column(Modifier.weight(1f).padding(start = 12.dp)) {
                    Text(i.satellite ?: i.title, fontWeight = FontWeight.Bold)
                    if (i.satellite != null) Text(i.title, fontSize = 13.sp)
                    Text(day.format(Date(i.time)) + if (i.complete) "" else "  ·  " + stringResource(R.string.sat_incomplete), fontSize = 12.sp, color = Color.LightGray)
                }
            }
        }
    }
}

@Composable
private fun ImageDialog(i: SatImage, close: () -> Unit) = Dialog(close, DialogProperties(usePlatformDefaultWidth = false)) {
    var zoom by remember { mutableStateOf(1f) }
    var at by remember { mutableStateOf(Offset.Zero) }
    var deleting by remember { mutableStateOf(false) }
    val context = LocalContext.current
    val good = stringResource(R.string.saved_gallery)
    val bad = stringResource(R.string.not_saved)
    Column(Modifier.fillMaxSize().background(Color.Black)) {
        FlowRow(Modifier.fillMaxWidth().padding(horizontal = 4.dp)) {
            TextButton(close) { Text("‹ " + stringResource(R.string.close)) }
            TextButton({ Satellites.export(i.file) { ok -> context.mainExecutor.execute { Toast.makeText(context, if (ok) good else bad, Toast.LENGTH_SHORT).show() } } }) { Text(stringResource(R.string.to_gallery)) }
            TextButton({ deleting = true }) { Text(stringResource(R.string.sat_delete), color = Color(0xFFFF6B6B)) }
        }
        Text(listOfNotNull(about(i), i.hz.takeIf { it > 0 }?.let { mhz(it) + " MHz" }, if (i.width > 0) "${i.width}×${i.height}" else null, i.top?.let { stringResource(R.string.sat_top, it) },
            if (i.complete) null else stringResource(R.string.sat_incomplete)).joinToString("  ·  "), Modifier.padding(16.dp, 2.dp), Color.LightGray, fontSize = 12.sp)
        Box(Modifier.weight(1f).fillMaxWidth().clipToBounds().pointerInput(Unit) {
            detectTransformGestures { centroid, pan, scale, _ ->
                val next = (zoom * scale).coerceIn(1f, 12f)
                val c = centroid - Offset(size.width / 2f, size.height / 2f)
                at = if (next == 1f) Offset.Zero else c + pan - (c - at) * (next / zoom)
                zoom = next
            }
        }) {
            bitmap(i.file, 2000)?.let { Image(it, null, Modifier.fillMaxSize().graphicsLayer { scaleX = zoom; scaleY = zoom; translationX = at.x; translationY = at.y }) }
        }
    }
    if (deleting) AlertDialog({ deleting = false }, confirmButton = { TextButton({ Satellites.delete(i); close() }) { Text(stringResource(R.string.sat_delete)) } },
        dismissButton = { TextButton({ deleting = false }) { Text(stringResource(R.string.cancel)) } }, text = { Text(stringResource(R.string.sat_delete_ask)) })
}
