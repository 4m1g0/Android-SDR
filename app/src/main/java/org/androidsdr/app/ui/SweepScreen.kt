package org.androidsdr.app.ui

import androidx.compose.ui.Alignment
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.androidsdr.app.AppId
import org.androidsdr.app.Feeds
import org.androidsdr.app.History
import org.androidsdr.app.Mode
import org.androidsdr.app.R
import org.androidsdr.app.Radio
import org.androidsdr.app.Signal
import org.androidsdr.app.Suggestion
import org.androidsdr.app.SweepHistory
import java.util.Locale
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.roundToLong

fun mhz(hz: Double, decimals: Int = 4): String = String.format(Locale.US, "%.${decimals}f", hz / 1e6)

private val RANGES = listOf(R.string.range_fm to (88.0 to 108.0), R.string.range_air to (118.0 to 137.0), R.string.range_vhf to (137.0 to 174.0),
    R.string.range_tetra to (380.0 to 400.0), R.string.range_ham70 to (430.0 to 440.0), R.string.range_uhf to (440.0 to 470.0),
    R.string.range_868 to (863.0 to 870.0), R.string.range_all to (24.0 to 1766.0))

private val LABELS = mapOf(
    "broadcast" to R.string.sig_broadcast, "narrow_in_fm" to R.string.sig_narrow, "vor" to R.string.sig_vor, "airband" to R.string.sig_airband,
    "voice" to R.string.sig_voice, "voice_am" to R.string.sig_voice_am, "weather_sat" to R.string.sig_weather, "wideband" to R.string.sig_wideband,
    "aprs" to R.string.sig_aprs, "ham2m" to R.string.sig_ham, "ham70" to R.string.sig_ham, "ais" to R.string.sig_ais, "marine" to R.string.sig_marine,
    "tetra_emergency" to R.string.sig_tetra, "tetra" to R.string.sig_tetra, "sonde" to R.string.sig_sonde, "pmr" to R.string.sig_pmr, "dmr" to R.string.sig_dmr,
    "sensor433" to R.string.sig_sensor, "sensor868" to R.string.sig_sensor, "lora" to R.string.sig_lora, "pmr446" to R.string.scan_pmr446,
    "dvbt" to R.string.sig_dvbt, "gsm" to R.string.sig_mobile, "adsb" to R.string.app_adsb, "ssr" to R.string.sig_ssr, "gps" to R.string.sig_gps,
)

@Composable
private fun name(s: Suggestion) = stringResource(LABELS[s.label] ?: R.string.sig_unknown)

/** The measured centre is some hundreds of Hz off: the channel it must be. */
private fun onRaster(hz: Double, mode: Mode?): Double {
    val step = when (mode) { Mode.WFM -> 50e3; Mode.AM -> 5e3; else -> 6.25e3 }
    return (hz / step).roundToLong() * step
}

@Composable
fun ColumnScope.SweepScreen() {
    val live by Feeds.sweep.collectAsStateWithLifecycle()
    val past by History.past.collectAsStateWithLifecycle()
    val center = (live.start + live.stop) / 2
    val span = live.stop - live.start
    val s = past.at?.let { SweepHistory.until(center, span, it, 1).firstOrNull() }?.let { live.copy(signals = it.signals) } ?: live
    val radio by Radio.state.collectAsStateWithLifecycle()
    var custom by remember { mutableStateOf(false) }
    var chosen by remember { mutableStateOf<Signal?>(null) }
    fun near(hz: Double) = s.signals.minByOrNull { abs(it.freq - hz) }?.takeIf { abs(it.freq - hz) < max(it.width / 2, (s.stop - s.start) / 60) }
        ?: Signal(-1, hz, 0.0, 0.0, 0, true, listOf(Suggestion(AppId.FM, Mode.NFM, "unknown")))

    Panes(0.55f, {
        // One line that slides: nine ranges in several lines would take the picture's room.
        LazyRow(contentPadding = PaddingValues(horizontal = 12.dp), horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
            item { Text(stringResource(R.string.home_range), fontSize = 12.sp, color = Dim) }
            item { SmallChip(stringResource(R.string.custom), RANGES.none { it.second.first * 1e6 == s.start && it.second.second * 1e6 == s.stop }) { custom = true } }
            items(RANGES) { (title, r) -> SmallChip(stringResource(title), r.first * 1e6 == s.start && r.second * 1e6 == s.stop) { Feeds.setRange(r.first * 1e6, r.second * 1e6) } }
        }
        if (s.steps > 1 && s.seconds > 1.5 || s.seconds == 0.0 && s.steps > 1) LinearProgressIndicator({ s.done.toFloat() / s.steps }, Modifier.fillMaxWidth())
    }, {
        PastBar(SweepHistory.range(center, span))
        Text(stringResource(R.string.sweep_stats, mhz(s.start, 1), mhz(s.stop, 1), s.signals.size, s.seconds), Modifier.padding(12.dp, 4.dp), fontSize = 12.sp)
        Text(stringResource(R.string.home_sweep_hint), Modifier.padding(horizontal = 12.dp), fontSize = 12.sp, color = Accent)
        LazyColumn(Modifier.weight(1f)) {
            items(s.signals, key = { it.id }) { g ->
                Row(Modifier.fillMaxWidth().clickable { chosen = g }.padding(12.dp, 6.dp)) {
                    Text(mhz(g.freq), Modifier.weight(1f), fontFamily = FontFamily.Monospace, color = if (g.active) Color.White else Color.Gray)
                    Text(g.suggestions.firstOrNull()?.let { name(it) }.orEmpty(), Modifier.weight(1.3f).padding(horizontal = 6.dp), fontSize = 13.sp, maxLines = 2)
                    Text(String.format(Locale.US, "%.0f kHz  %.0f dB", g.width / 1e3, g.snr), fontSize = 12.sp, color = Color.LightGray)
                }
            }
        }
    }) { Spectrum(radio) { chosen = near(it) } }
    chosen?.let { g ->
        AlertDialog({ chosen = null }, confirmButton = { TextButton({ chosen = null }) { Text(stringResource(R.string.close)) } }, title = { Text(mhz(g.freq) + " MHz") }, text = {
            Column {
                if (g.id >= 0) Text(stringResource(R.string.signal_details, g.width / 1e3, g.snr, g.duty))
                if (g.suggestions.any { it.app != null }) Text(stringResource(R.string.home_open_with), Modifier.padding(top = 10.dp), color = Accent, fontSize = 13.sp)
                for (o in g.suggestions) {
                    if (o.app == null) Text(name(o), Modifier.padding(top = 8.dp))
                    else Button({ chosen = null; Radio.open(o.app, onRaster(g.freq, o.mode).takeIf { o.app.frequency != null }, o.mode) }, Modifier.fillMaxWidth().padding(top = 8.dp)) {
                        Text(name(o) + " · " + stringResource(o.app.title) + (o.mode?.let { " " + it.name } ?: ""))
                    }
                }
            }
        })
    }
    if (custom) RangeDialog(s.start, s.stop) { custom = false }
}

@Composable
private fun RangeDialog(start: Double, stop: Double, close: () -> Unit) {
    var a by remember { mutableStateOf(mhz(start, 3)) }
    var b by remember { mutableStateOf(mhz(stop, 3)) }
    fun hz(t: String) = t.replace(',', '.').toDoubleOrNull()?.times(1e6)?.takeIf { it in 1e6..6000e6 }
    val from = hz(a)
    val to = hz(b)
    val good = from != null && to != null && to - from >= 200e3
    AlertDialog(close, confirmButton = { TextButton({ if (from != null && to != null) Feeds.setRange(from, to); close() }, enabled = good) { Text(stringResource(R.string.accept)) } },
        dismissButton = { TextButton(close) { Text(stringResource(R.string.cancel)) } }, title = { Text(stringResource(R.string.range)) }, text = {
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                for ((t, set) in listOf(a to { v: String -> a = v }, b to { v: String -> b = v }))
                    OutlinedTextField(t, set, Modifier.weight(1f), singleLine = true, keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal))
            }
        })
}
