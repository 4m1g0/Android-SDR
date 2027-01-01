package org.lizardapps.sdr.ui

import androidx.compose.material3.OutlinedTextField
import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.location.LocationManager
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import android.content.res.Resources
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.ContextCompat
import androidx.core.location.LocationManagerCompat
import androidx.lifecycle.compose.LifecycleStartEffect
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.util.Locale
import kotlin.math.abs
import kotlinx.coroutines.launch
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.lizardapps.sdr.AppId
import org.lizardapps.sdr.AprsIs
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.History
import org.lizardapps.sdr.MapState
import org.lizardapps.sdr.NativeText
import org.lizardapps.sdr.R
import org.lizardapps.sdr.RadioState
import org.lizardapps.sdr.SondeHub
import org.lizardapps.sdr.SondeLog
import org.lizardapps.sdr.Target
import org.lizardapps.sdr.double
import org.lizardapps.sdr.objects
import org.lizardapps.sdr.text

@SuppressLint("MissingPermission")                   // only called once it has been granted
private fun locate(context: Context) {
    val m = context.getSystemService(LocationManager::class.java)
    val provider = listOf(LocationManager.NETWORK_PROVIDER, LocationManager.GPS_PROVIDER).firstOrNull { it in m.getProviders(true) } ?: return
    LocationManagerCompat.getCurrentLocation(m, provider, null as android.os.CancellationSignal?, ContextCompat.getMainExecutor(context)) { if (it != null) Feeds.setHome(it.latitude, it.longitude) }
}

/** Asks the phone where it is. */
@Composable
fun PositionButton(modifier: Modifier) {
    val context = LocalContext.current
    val permission = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { if (it.values.any { ok -> ok }) locate(context) }
    TextButton({ permission.launch(arrayOf(Manifest.permission.ACCESS_COARSE_LOCATION, Manifest.permission.ACCESS_FINE_LOCATION)) }, modifier) { Text(stringResource(R.string.my_position), fontSize = 12.sp) }
}

@Composable
fun ColumnScope.MapScreen(radio: RadioState) = key(radio.app) {
    val live by Feeds.map(radio.app).collectAsStateWithLifecycle()
    val at = History.past.collectAsStateWithLifecycle().value.at
    val past by produceState<MapState?>(null, at) { value = at?.let { withContext(Dispatchers.Default) { History.map(radio.app, it) } } }
    val s = if (at == null) live else past ?: live
    val home by Feeds.home.collectAsStateWithLifecycle()
    var selected by remember { mutableStateOf<String?>(null) }
    var place by remember { mutableStateOf<Pair<Double, Double>?>(null) }
    var packets by remember { mutableStateOf(false) }           // APRS: the messages, instead of the stations
    val sonde = radio.app == AppId.SONDE
    var graphs by rememberSaveable { mutableStateOf<String?>(null) }           // the serial of the page that is open
    var download by rememberSaveable { mutableStateOf<String?>(null) }
    var flights by rememberSaveable { mutableStateOf(false) }
    var hubOpen by rememberSaveable { mutableStateOf(false) }
    if (sonde) LifecycleStartEffect(Unit) {                      // SondeHub is only asked while somebody looks
        SondeHub.watching(true)
        onStopOrDispose { SondeHub.watching(false) }
    }
    val aprs = radio.app == AppId.APRS
    if (aprs) LifecycleStartEffect(Unit) {                      // and APRS-IS only read
        AprsIs.watching(true)
        onStopOrDispose { AprsIs.watching(false) }
    }
    val hub by SondeHub.state.collectAsStateWithLifecycle()
    val internet by AprsIs.state.collectAsStateWithLifecycle()
    // What others receive: never what this phone receives too, and not in the past.
    val theirs = if (at != null) emptyList() else if (sonde && hub.settings.show) hub.targets else if (aprs && internet.settings.show) internet.targets else emptyList()
    val others = if (theirs.isEmpty()) theirs else {
        val mine = s.targets.mapTo(HashSet()) { it.id }
        theirs.filter { it.id.substringBefore('/') !in mine }.distinctBy { it.id }
    }
    val targets = if (others.isEmpty()) s.targets else s.targets + others
    var query by rememberSaveable { mutableStateOf("") }
    var view by remember { mutableStateOf<MapView?>(null) }

    // With something selected its values need the room: a smaller map, and what is not about it comes back on closing.
    val open = targets.any { it.id == selected && !it.json.has("mark") }
    Panes(if (open) 0.3f else 0.55f, {
        if (radio.app.frequency != null) Dial(radio)
        val channels = s.stats.optJSONArray("channels")?.objects().orEmpty()
        if (channels.isNotEmpty()) Text(channels.joinToString("   ") { mhz(it.getDouble("freq_hz"), 3) + " " + (it.text("serial") ?: it.text("type") ?: "?") },
            Modifier.padding(horizontal = 16.dp), fontSize = 12.sp, color = Accent, maxLines = 2)
    }, {
        if (!open || at != null) PastBar(remember(live) { History.range(radio.app) })
        val st = live.stats
        val listed = targets.filter { !it.json.has("mark") }
        if (sonde && !open) FlowRow(Modifier.padding(horizontal = 12.dp), Arrangement.spacedBy(8.dp)) {
            OutlinedButton({ flights = true }) { Text(stringResource(R.string.flights), fontSize = 13.sp) }
            OutlinedButton({ hubOpen = true }) { Text(stringResource(if (hub.settings.show || hub.settings.upload) R.string.hub_button_on else R.string.hub_button), fontSize = 13.sp) }
        }
        if (aprs) FlowRow(Modifier.padding(horizontal = 12.dp), Arrangement.spacedBy(8.dp), itemVerticalAlignment = Alignment.CenterVertically) {
            FilterChip(!packets, { packets = false }, { Text(stringResource(R.string.stations) + " ${listed.size}", fontSize = 13.sp) })
            FilterChip(packets, { packets = true }, { Text(stringResource(R.string.packets) + " ${st.optInt("decoded")}", fontSize = 13.sp) })
            AprsIsButton()
        } else if (!open) {
            val range = st.double("max_range_km") ?: 0.0
            val own = listed.filter { !it.json.optBoolean("hub") }
            Text(stringResource(R.string.map_stats, own.size, own.count { it.lat != null }, if (sonde) st.optLong("frames") else st.optLong("messages")) +
                (if (range > 0) stringResource(R.string.map_range, range) else "") +
                (if (listed.size > own.size) stringResource(R.string.hub_others, listed.size - own.size) else ""), Modifier.padding(12.dp, 4.dp), fontSize = 12.sp)
        }
        // Aircraft in an emergency and the distress beacons of the sea: above everything, a tap opens who it is.
        for ((id, line) in alarms(radio.app, s, LocalResources.current)) Text("⚠ $line", Modifier.fillMaxWidth().clickable { selected = id }.padding(12.dp, 4.dp),
            fontSize = 13.sp, fontWeight = FontWeight.Bold, color = MaterialTheme.colorScheme.error)
        // The details leave room for a line or two: the list is always seen.
        BoxWithConstraints(Modifier.weight(1f).fillMaxWidth()) {
            val room = maxOf(maxHeight - 72.dp, maxHeight * 0.6f)
            Column {
                listed.find { it.id == selected }?.let { t -> key(t.id) { Details(t, radio.app, Modifier.heightIn(max = room), { selected = null }, { graphs = it }, { download = it }) } }
                if (packets) PacketList(Feeds.aprs.collectAsStateWithLifecycle().value.let { p -> if (at == null) p else p.filter { it.time <= at } }, Modifier.weight(1f))
                else LazyColumn(Modifier.weight(1f)) {
                    if (listed.size > 5 || query.isNotEmpty()) item("search") {
                        OutlinedTextField(query, { query = it }, Modifier.fillMaxWidth().padding(horizontal = 12.dp), singleLine = true,
                            label = { Text(stringResource(R.string.map_search)) }, trailingIcon = { if (query.isNotEmpty()) TextButton({ query = "" }) { Text("✕") } })
                    }
                    items(listed.filter { matches(it, query) }.sortedBy { it.json.double("distance_km") ?: 1e9 }, key = { it.id }) { t -> TargetRow(t, radio.app, selected == t.id) { selected = if (selected == t.id) null else t.id } }
                }
            }
        }
    }) {
        Box(Modifier.clipToBounds()) {
            AndroidView({ c -> MapView(c).also { v -> view = v; v.app = radio.app; v.onSelect = { selected = it }; v.onLongPress = { la, lo -> place = la to lo } } }, Modifier.fillMaxSize()) {
                it.targets = targets
                it.home = home
                it.selected = selected
            }
            PositionButton(Modifier.padding(6.dp).background(Colors.surface.copy(alpha = 0.8f)))
            MapMenu(radio.app, s.targets.filter { !it.json.has("mark") }, if (aprs) Feeds.aprs.collectAsStateWithLifecycle().value else emptyList(), home != null,
                { view?.fit() }, Modifier.align(Alignment.TopEnd).padding(6.dp).background(Colors.surface.copy(alpha = 0.8f)))
        }
    }
    place?.let { (la, lo) ->
        AlertDialog({ place = null }, confirmButton = { TextButton({ Feeds.setHome(la, lo); place = null }) { Text(stringResource(R.string.accept)) } },
            dismissButton = { TextButton({ place = null }) { Text(stringResource(R.string.cancel)) } },
            text = { Text(stringResource(R.string.set_home, String.format(Locale.US, "%.4f, %.4f", la, lo))) })
    }
    if (flights) FlightList({ flights = false }) { graphs = it }
    graphs?.let { FlightPage(it) { graphs = null } }
    download?.let { DownloadDialog(it) { download = null } }
    if (hubOpen) SondeHubDialog { hubOpen = false }
}

/** The lines of the emergencies, each with the target it is about. */
private fun alarms(app: AppId, s: MapState, r: Resources): List<Pair<String, String>> = when (app) {
    AppId.ADSB -> s.targets.mapNotNull { t -> t.json.text("emergency")?.takeIf { it != "none" }?.let { t.id to r.getString(R.string.map_emergency, t.name, t.json.text("squawk") ?: it) } }
    AppId.AIS -> s.stats.optJSONArray("alerts")?.objects().orEmpty().filter { it.optBoolean("active", true) }.map { a ->
        val id = a.optString("mmsi")
        id to listOfNotNull(a.text("title") ?: a.text("kind"), id, a.double("distance_km")?.let { r.getString(R.string.det_away, fixed(it, 1)) }, a.text("text")).joinToString("  ·  ")
    }
    else -> emptyList()
}

/** Whether a target is what was searched: its names, numbers and texts. */
private fun matches(t: Target, query: String) = query.isBlank() || sequenceOf(t.name, t.id)
    .plus(listOf("flight", "squawk", "callsign", "destination", "comment", "type", "symbol_name", "country").asSequence().mapNotNull { t.json.text(it) })
    .any { it.contains(query.trim(), ignoreCase = true) }

@Composable
private fun TargetRow(t: Target, app: AppId, chosen: Boolean, click: () -> Unit) {
    val from = if (t.json.optBoolean("hub")) "SondeHub" else if (t.json.optBoolean("net")) "APRS-IS" else null
    val hub = from != null
    Row(Modifier.fillMaxWidth().clickable(onClick = click).background(if (chosen) Colors.surface else Color.Transparent).padding(12.dp, 5.dp), Arrangement.spacedBy(8.dp)) {
        Text(if (hub) "○" else "●", color = Color(look(app, t).color).copy(alpha = if (hub) 0.6f else 1f))
        FlowRow(Modifier.weight(1f), Arrangement.SpaceBetween) {
            Column(Modifier.padding(end = 8.dp)) {
                Text(t.name, maxLines = 1, color = if (hub) Color.LightGray else Color.White)
                if (from != null) Text(from + (receiver(t)?.let { " · $it" } ?: ""), fontSize = 11.sp, color = Accent, maxLines = 1)
            }
            Text(summary(t, app, LocalResources.current), fontSize = 12.sp, color = Color.LightGray)
        }
    }
}

/** Who received a sonde of SondeHub. */
private fun receiver(t: Target) = t.json.text("uploader_callsign") ?: t.json.text("uploader")

/** Up or down and how fast. */
private fun arrow(v: Double, decimals: Int) = (if (v >= 0.05) "↑ " else if (v <= -0.05) "↓ " else "") + fixed(abs(v), decimals)

/** The line of the list: few values, each with something that says what it is. */
private fun summary(t: Target, app: AppId, r: Resources): String {
    fun number(key: String, decimals: Int = 0) = t.json.double(key)?.let { fixed(it, decimals) }
    fun altitude(key: String, unit: String) = number(key)?.let { r.getString(R.string.det_alt_short, "$it $unit") }
    return when (app) {
        AppId.AIS -> listOf(number("speed", 1)?.let { "$it kn" })
        AppId.APRS -> listOf(t.json.text("symbol_name")?.let { NativeText.of(r, it) }, number("speed")?.let { "$it km/h" })
        AppId.SONDE -> listOf(t.json.text("type"), altitude("alt_m", "m"), t.json.double("climb")?.let { arrow(it, 1) + " m/s" })
        else -> listOf(altitude("alt_baro", "ft"), number("gs")?.let { "$it kn" }, t.json.double("baro_rate")?.takeIf { abs(it) >= 100 }?.let { arrow(it, 0) + " ft/min" })
    }.plus(number("distance_km")?.let { r.getString(R.string.det_away, it) }).filterNotNull().joinToString("  ·  ")
}

/** Everything known about a target, each value with its name and unit. */
private fun details(t: Target, app: AppId, r: Resources): List<Value> {
    val j = t.json
    val out = ArrayList<Value>()
    fun add(label: Int, value: String?, unit: String = "", help: Int = 0) {
        if (value != null) out.add(Value(r.getString(label), value, unit, if (help == 0) null else r.getString(help)))
    }
    fun number(label: Int, key: String, unit: String = "", decimals: Int = 0, help: Int = 0) = add(label, j.double(key)?.let { fixed(it, decimals) }, unit, help)
    fun text(label: Int, key: String, help: Int = 0) = add(label, j.text(key)?.let { NativeText.of(r, it) }, "", help)
    fun knots(label: Int, key: String, decimals: Int) = j.double(key)?.let { add(label, fixed(it, decimals), "kn (${fixed(it * 1.852, 0)} km/h)", R.string.det_knots_help) }
    fun feet(label: Int, key: String, help: Int) = j.double(key)?.let { add(label, fixed(it, 0), "ft (${fixed(it * 0.3048, 0)} m)", help) }
    fun degrees(label: Int, v: Double?, help: Int) = add(label, v?.let { fixed(it, 0) + "°" }, "", help)
    fun away() {
        number(R.string.det_distance, "distance_km", "km", 1, R.string.det_distance_help)
        degrees(R.string.det_bearing, j.double("bearing"), R.string.det_bearing_help)
    }
    fun signal() {
        number(R.string.det_snr, "snr_db", "dB", 0, R.string.det_snr_help)
        if (j.double("snr_db") == null) number(R.string.det_level, if (j.has("rssi")) "rssi" else "level_db", "dBFS", 0, R.string.det_level_help)
    }
    when (app) {
        AppId.SONDE -> {
            add(R.string.det_received_by, receiver(t))
            add(R.string.det_type, j.text("subtype") ?: j.text("type"))
            add(R.string.det_frequency, j.double("freq_hz")?.takeIf { it > 0 }?.let { mhz(it, 3) }, "MHz")
            val phase = when (j.text("phase")) { "ascent" -> R.string.det_ascent; "descent" -> R.string.det_descent; "landed" -> R.string.det_landed; "ground" -> R.string.det_ground; else -> 0 }
            if (phase != 0) add(R.string.det_phase, r.getString(phase), "", R.string.det_phase_help)
            number(R.string.det_altitude, "alt_m", "m", 0, R.string.det_altitude_help)
            add(R.string.det_climb, j.double("climb")?.let { arrow(it, 1) }, "m/s", R.string.det_climb_help)
            j.double("speed")?.let { add(R.string.det_speed, fixed(it, 1), "m/s (${fixed(it * 3.6, 0)} km/h)", R.string.det_speed_help) }
            degrees(R.string.det_heading, j.double("heading"), R.string.det_heading_help)
            number(R.string.det_temperature, "temp", "°C", 1)
            number(R.string.det_humidity, "humidity", "%", 0, R.string.det_humidity_help)
            number(R.string.det_pressure, "pressure", "hPa", 1, R.string.det_pressure_help)
            add(R.string.det_burst, j.optJSONObject("burst")?.double("alt_m")?.let { fixed(it, 0) }, "m", R.string.det_burst_help)
            number(R.string.det_max_alt, "max_alt", "m")
            away()
            degrees(R.string.det_elevation, j.double("elevation"), R.string.det_elevation_help)
            j.optJSONObject("landing")?.let { l ->
                val now = l.optBoolean("if_now")
                if (l.double("lat") != null) add(if (now) R.string.det_landing_now else R.string.det_landing, String.format(Locale.US, "%.4f, %.4f", l.optDouble("lat"), l.optDouble("lon")), "",
                    if (l.optBoolean("measured")) R.string.det_landing_measured_help else R.string.det_landing_assumed_help)
                add(R.string.det_lands_in, l.double("in_s")?.let { fixed(it / 60, 0) }, "min", if (now) R.string.det_lands_now_help else 0)
            }
            number(R.string.det_sats, "sats", "", 0, R.string.det_sats_help)
            number(R.string.det_battery, "battery", "V", 1, R.string.det_battery_help)
            signal()
            number(R.string.det_frames, "frames", "", 0, R.string.det_frames_help)
            number(R.string.det_age, "age", "s", 0, R.string.det_age_help)
        }
        AppId.APRS -> {
            text(R.string.det_type, "symbol_name")
            number(R.string.det_speed, "speed", "km/h")
            degrees(R.string.det_heading, t.course, R.string.det_heading_help)
            number(R.string.det_altitude, "altitude_m", "m")
            away()
            j.optJSONObject("weather")?.let { w ->
                add(R.string.det_temperature, w.double("temp_c")?.let { fixed(it, 1) }, "°C")
                add(R.string.det_humidity, w.double("humidity")?.let { fixed(it, 0) }, "%", R.string.det_humidity_help)
                add(R.string.det_pressure, w.double("pressure_hpa")?.let { fixed(it, 1) }, "hPa")
                add(R.string.det_wind, w.double("wind_speed_kmh")?.let { fixed(it, 0) }, "km/h")
            }
            signal()
            number(R.string.det_age, "age", "s", 0, R.string.det_age_help)
        }
        AppId.AIS -> {
            add(R.string.det_mmsi, j.text("mmsi"), "", R.string.det_mmsi_help)
            text(R.string.det_type, "ship_type_text")
            text(R.string.det_status, "status_text")
            add(R.string.det_country, j.text("country"))
            add(R.string.det_callsign, j.text("callsign"))
            knots(R.string.det_speed, "speed", 1)
            degrees(R.string.det_course, j.double("course"), R.string.det_course_help)
            degrees(R.string.det_bow, j.double("heading"), R.string.det_bow_help)
            number(R.string.det_length, "length", "m")
            number(R.string.det_beam, "beam", "m", 0, R.string.det_beam_help)
            number(R.string.det_draught, "draught", "m", 1, R.string.det_draught_help)
            add(R.string.det_eta, j.text("eta"), "", R.string.det_eta_help)
            away()
            signal()
            number(R.string.det_age, "age", "s", 0, R.string.det_age_help)
        }
        else -> {
            add(R.string.det_hex, t.id.uppercase(), "", R.string.det_hex_help)
            add(R.string.det_country, j.text("country"))
            add(R.string.det_squawk, j.text("squawk"), "", R.string.det_squawk_help)
            add(R.string.det_category, j.text("category"), "", R.string.det_category_help)
            feet(R.string.det_altitude, "alt_baro", R.string.det_alt_baro_help)
            add(R.string.det_climb, j.double("baro_rate")?.let { arrow(it, 0) }, "ft/min" + (j.double("baro_rate")?.let { " (${fixed(abs(it) * 0.00508, 1)} m/s)" } ?: ""), R.string.det_climb_help)
            knots(R.string.det_speed, "gs", 0)
            degrees(R.string.det_course, t.course, R.string.det_course_help)
            away()
            signal()
            add(R.string.det_emergency, j.text("emergency")?.takeIf { it != "none" })
            number(R.string.det_age, "seen", "s", 0, R.string.det_age_help)
        }
    }
    return out
}

/** The selected target. The name and the buttons stay; the values scroll if there is no room for all of them. */
@Composable
private fun Details(t: Target, app: AppId, modifier: Modifier, close: () -> Unit, graphs: (String) -> Unit, download: (String) -> Unit) = Column(modifier.fillMaxWidth().background(Colors.surface).padding(horizontal = 12.dp)) {
    val r = LocalResources.current
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(if (t.name.equals(t.id, true)) t.name else "${t.name}  ·  ${t.id.uppercase()}", Modifier.weight(1f), fontWeight = FontWeight.Bold)
        TextButton(close) { Text(stringResource(R.string.close), fontSize = 13.sp) }
    }
    if (app == AppId.SONDE) {
        val hub = t.json.optBoolean("hub")
        val logged = SondeLog.flights.collectAsStateWithLifecycle().value.any { it.serial == t.id }
        val scope = rememberCoroutineScope()
        var fetching by remember { mutableStateOf(false) }
        var failed by remember { mutableStateOf(false) }
        FlowRow(Modifier.padding(bottom = 6.dp), Arrangement.spacedBy(8.dp), Arrangement.spacedBy(4.dp), itemVerticalAlignment = Alignment.CenterVertically) {
            if (!hub || logged) {
                Button({ graphs(t.id) }) { Text(stringResource(R.string.graphs), fontSize = 13.sp) }
                OutlinedButton({ download(t.id) }) { Text(stringResource(R.string.download), fontSize = 13.sp) }
            }
            if (hub) OutlinedButton({
                fetching = true
                failed = false
                scope.launch {
                    val ok = SondeHub.flight(t.id)
                    fetching = false
                    failed = !ok
                    if (ok) graphs(t.id)
                }
            }, enabled = !fetching) { Text(stringResource(R.string.hub_flight), fontSize = 13.sp) }
            if (fetching) CircularProgressIndicator(Modifier.size(22.dp), strokeWidth = 2.dp)
        }
        if (failed) Text(stringResource(R.string.hub_flight_failed), fontSize = 12.sp, color = MaterialTheme.colorScheme.error)
    }
    Column(Modifier.weight(1f, fill = false).verticalScroll(rememberScrollState()).padding(bottom = 6.dp).testTag("details"), Arrangement.spacedBy(6.dp)) {
        Values(details(t, app, r))
        val free = listOfNotNull(
            t.json.text("comment"), t.json.text("status")?.let { NativeText.of(r, it) }.takeIf { app == AppId.APRS },
            t.json.text("destination")?.let { r.getString(R.string.det_destination, it) }, t.json.text("path")?.let { r.getString(R.string.det_path, it) },
            t.json.text("xdata")?.let { "XDATA: $it" }, r.getString(R.string.det_encrypted).takeIf { t.json.optBoolean("encrypted") },
        )
        for (line in free) Text(line, fontSize = 13.sp)
    }
}
