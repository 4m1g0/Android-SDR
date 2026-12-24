package org.androidsdr.app.ui

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.location.LocationManager
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.ContextCompat
import androidx.core.location.LocationManagerCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.util.Locale
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.androidsdr.app.AppId
import org.androidsdr.app.Feeds
import org.androidsdr.app.History
import org.androidsdr.app.MapState
import org.androidsdr.app.NativeText
import org.androidsdr.app.R
import org.androidsdr.app.RadioState
import org.androidsdr.app.Target
import org.androidsdr.app.double
import org.androidsdr.app.objects
import org.androidsdr.app.text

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

    Panes(0.55f, {
        if (radio.app.frequency != null) Dial(radio)
        val channels = s.stats.optJSONArray("channels")?.objects().orEmpty()
        if (channels.isNotEmpty()) Text(channels.joinToString("   ") { mhz(it.getDouble("freq_hz"), 3) + " " + (it.text("serial") ?: it.text("type") ?: "?") },
            Modifier.padding(horizontal = 16.dp), fontSize = 12.sp, color = Accent, maxLines = 2)
    }, {
        PastBar(remember(live) { History.range(radio.app) })
        val st = live.stats
        val listed = s.targets.filter { !it.json.has("mark") }
        if (radio.app == AppId.APRS) Row(Modifier.padding(horizontal = 12.dp), Arrangement.spacedBy(6.dp)) {
            FilterChip(!packets, { packets = false }, { Text(stringResource(R.string.stations) + " ${listed.size}", fontSize = 13.sp) })
            FilterChip(packets, { packets = true }, { Text(stringResource(R.string.packets) + " ${st.optInt("decoded")}", fontSize = 13.sp) })
        } else {
            val range = st.double("max_range_km") ?: 0.0
            Text(stringResource(R.string.map_stats, listed.size, listed.count { it.lat != null }, if (radio.app == AppId.SONDE) st.optLong("frames") else st.optLong("messages")) +
                if (range > 0) stringResource(R.string.map_range, range) else "", Modifier.padding(12.dp, 4.dp), fontSize = 12.sp)
        }
        listed.find { it.id == selected }?.let { Details(it, radio.app) }
        if (packets) PacketList(Feeds.aprs.collectAsStateWithLifecycle().value.let { p -> if (at == null) p else p.filter { it.time <= at } }, Modifier.weight(1f))
        else LazyColumn(Modifier.weight(1f)) {
            items(listed.sortedBy { it.json.double("distance_km") ?: 1e9 }, key = { it.id }) { t ->
                Row(Modifier.fillMaxWidth().clickable { selected = if (selected == t.id) null else t.id }
                    .background(if (selected == t.id) Colors.surface else Color.Transparent).padding(12.dp, 5.dp), Arrangement.spacedBy(8.dp)) {
                    Text("●", color = Color(look(radio.app, t).color))
                    Text(t.name, Modifier.weight(1f), maxLines = 1)
                    Text(summary(t, radio.app), fontSize = 12.sp, color = Color.LightGray)
                }
            }
        }
    }) {
        Box(Modifier.clipToBounds()) {
            AndroidView({ c -> MapView(c).also { v -> v.app = radio.app; v.onSelect = { selected = it }; v.onLongPress = { la, lo -> place = la to lo } } }, Modifier.fillMaxSize()) {
                it.targets = s.targets
                it.home = home
                it.selected = selected
            }
            PositionButton(Modifier.padding(6.dp).background(Colors.surface.copy(alpha = 0.8f)))
        }
    }
    place?.let { (la, lo) ->
        AlertDialog({ place = null }, confirmButton = { TextButton({ Feeds.setHome(la, lo); place = null }) { Text(stringResource(R.string.accept)) } },
            dismissButton = { TextButton({ place = null }) { Text(stringResource(R.string.cancel)) } },
            text = { Text(stringResource(R.string.set_home, String.format(Locale.US, "%.4f, %.4f", la, lo))) })
    }
}

private fun number(t: Target, key: String, format: String) = t.json.double(key)?.let { String.format(Locale.US, format, it) }

@Composable
private fun native(t: Target, key: String) = t.json.text(key)?.let { NativeText.of(LocalResources.current, it) }

@Composable
private fun summary(t: Target, app: AppId) = when (app) {
    AppId.AIS -> listOf(number(t, "speed", "%.1f kn"))
    AppId.APRS -> listOf(native(t, "symbol_name"), number(t, "speed", "%.0f km/h"))
    AppId.SONDE -> listOf(t.json.text("type"), number(t, "alt_m", "%.0f m"), number(t, "climb", "%+.1f m/s"))
    else -> listOf(number(t, "alt_baro", "%.0f ft"), number(t, "gs", "%.0f kn"))
}.plus(number(t, "distance_km", "%.0f km")).filterNotNull().joinToString("  ")

@Composable
private fun Details(t: Target, app: AppId) = Column(Modifier.fillMaxWidth().background(Colors.surface).padding(12.dp, 6.dp)) {
    Text("${t.name}  ·  ${t.id.uppercase()}", fontWeight = FontWeight.Bold)
    val weather = t.json.optJSONObject("weather")
    val landing = t.json.optJSONObject("landing")
    val rows = if (app == AppId.APRS) listOfNotNull(
        native(t, "symbol_name"), t.json.text("comment"), native(t, "status"), number(t, "speed", "%.0f km/h"), number(t, "altitude_m", "%.0f m"), number(t, "distance_km", "%.1f km"),
        weather?.double("temp_c")?.let { "%.1f °C".format(it) }, weather?.double("humidity")?.let { "%.0f %%".format(it) }, weather?.double("pressure_hpa")?.let { "%.1f hPa".format(it) },
        weather?.double("wind_speed_kmh")?.let { "≈ %.0f km/h".format(it) }, t.json.text("path"),
    ) else if (app == AppId.SONDE) listOfNotNull(
        t.json.text("subtype") ?: t.json.text("type"), mhz(t.json.optDouble("freq_hz", 0.0), 3) + " MHz", number(t, "alt_m", "%.0f m"), number(t, "climb", "%+.1f m/s"), number(t, "speed", "%.0f m/s"),
        number(t, "temp", "%.1f °C"), number(t, "humidity", "%.0f %%"), number(t, "pressure", "%.1f hPa"), number(t, "sats", "%.0f GPS"), number(t, "battery", "%.1f V"),
        number(t, "distance_km", "%.1f km"), number(t, "elevation", "%.0f°"), landing?.double("in_s")?.let { "▼ %.4f, %.4f  %.0f min".format(Locale.US, landing.optDouble("lat"), landing.optDouble("lon"), it / 60) },
    ) else listOfNotNull(
        t.json.text("country"), native(t, "ship_type_text"), native(t, "status_text"), t.json.text("callsign"), t.json.text("destination")?.let { "→ $it" },
        number(t, "length", "%.0f m"), t.json.text("squawk")?.let { "squawk $it" }, t.json.text("category"), number(t, "alt_baro", "%.0f ft"), number(t, "baro_rate", "%+.0f ft/min"),
        number(t, "gs", "%.0f kn"), number(t, "speed", "%.1f kn"), t.course?.let { String.format(Locale.US, "%.0f°", it) }, number(t, "distance_km", "%.1f km"),
        t.json.text("emergency")?.takeIf { it != "none" },
    )
    Text(rows.joinToString("  ·  "), fontSize = 13.sp)
}
