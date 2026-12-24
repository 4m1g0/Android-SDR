package org.androidsdr.app.ui

import android.app.Activity
import androidx.activity.compose.LocalActivity
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilterChip
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt
import kotlinx.coroutines.delay
import org.androidsdr.app.Language
import org.androidsdr.app.AppId
import org.androidsdr.app.Feeds
import org.androidsdr.app.Lora
import org.androidsdr.app.Mode
import org.androidsdr.app.Native
import org.androidsdr.app.Phase
import org.androidsdr.app.R
import org.androidsdr.app.Radio
import org.androidsdr.app.RadioState
import org.androidsdr.app.text

val Accent = Color(0xFF4FC3F7)
val Colors = darkColorScheme(primary = Accent, onPrimary = Color(0xFF05070F), background = Color(0xFF05070F), surface = Color(0xFF0B1220))

@Composable
fun ReceiverScreen(onUsb: () -> Unit) = MaterialTheme(colorScheme = Colors) {
    val lora by Lora.state.collectAsStateWithLifecycle()
    val s by Radio.state.collectAsStateWithLifecycle()
    val running = s.phase != Phase.IDLE
    val view = LocalView.current
    LaunchedEffect(running) { view.keepScreenOn = running }
    val lying = wide()
    LaunchedEffect(lying) {                     // lying down there is no height to spare; a swipe from the edge shows the bars
        val window = (view.context as? Activity)?.window ?: return@LaunchedEffect
        WindowCompat.getInsetsController(window, view).run {
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            if (lying) hide(WindowInsetsCompat.Type.systemBars()) else show(WindowInsetsCompat.Type.systemBars())
        }
    }
    var settings by rememberSaveable { mutableStateOf(false) }

    Surface(Modifier.fillMaxSize(), color = Colors.background) {
        Column(Modifier.safeDrawingPadding()) {
            val wide = wide()
            if (wide) Row(Modifier.fillMaxWidth().padding(end = 12.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
                AppMenu(s)
                Controls(s, onUsb) { settings = !settings }
            } else AppMenu(s)
            Box(Modifier.weight(1f).fillMaxWidth(), contentAlignment = Alignment.Center) {
                Column(Modifier.fillMaxSize()) {
                    when (s.app) {
                        AppId.FM -> FmScreen(s)
                        AppId.SWEEP -> SweepScreen()
                        AppId.SCANNER -> ScannerScreen(s)
                        AppId.ADSB, AppId.AIS, AppId.APRS, AppId.SONDE -> MapScreen(s)
                        AppId.ISM -> IsmScreen(s)
                        AppId.SAT -> SatScreen(s, onUsb)
                        AppId.TETRA, AppId.DMR -> VoiceScreen(s)
                        AppId.LORA -> LoraScreen(s)
                        AppId.ANTENNA -> AntennaScreen(s)
                    }
                }
                if (s.phase != Phase.RUNNING && (s.app != AppId.ANTENNA && s.app != AppId.SAT && (s.app != AppId.LORA || lora.packets.isEmpty()) || s.error != null)) {      // the calculator needs no receiver
                    Text(s.error ?: stringResource(if (s.message == R.string.idle && !s.app.demo) R.string.idle_usb else s.message), Modifier.background(Colors.surface.copy(alpha = 0.85f)).padding(16.dp))
                }
                if (settings && wide) Settings(s, Modifier.align(Alignment.TopEnd).width(SIDE).fillMaxHeight())
            }
            if (settings && !wide) Settings(s, Modifier)
            if (!wide) Row(Modifier.fillMaxWidth().padding(12.dp, 8.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) { Controls(s, onUsb) { settings = !settings } }
        }
    }
}

/** Start, stop and settings. */
@Composable
private fun RowScope.Controls(s: RadioState, onUsb: () -> Unit, onSettings: () -> Unit) {
    if (s.phase != Phase.IDLE) {
        Button({ Radio.stop() }) { Text(stringResource(R.string.stop)) }
    } else {
        Button(onUsb) { Text(stringResource(R.string.usb)) }
        if (s.app.demo) OutlinedButton({ Radio.startDemo() }) { Text(stringResource(R.string.demo)) }
    }
    Text(s.name, Modifier.weight(1f), fontSize = 12.sp, maxLines = 2)
    TextButton(onSettings) { Text(stringResource(R.string.settings)) }
}

/** The application in use; a tap shows all of them. */
@Composable
private fun AppMenu(s: RadioState) {
    var open by rememberSaveable { mutableStateOf(false) }
    TextButton({ open = true }, Modifier.padding(horizontal = 4.dp).testTag("apps")) {
        Text("${s.app.icon}  ${stringResource(s.app.title)}  ▾", fontSize = 18.sp)
    }
    if (open) Dialog({ open = false }, DialogProperties(usePlatformDefaultWidth = false)) {
        val wide = wide()
        LazyVerticalGrid(GridCells.Fixed(if (wide) 6 else 3), Modifier.width(if (wide) 620.dp else 330.dp).background(Colors.surface, RoundedCornerShape(16.dp)).padding(12.dp)) {
            items(AppId.entries) { a ->
                Column(Modifier.clickable { open = false; Radio.open(a) }.background(if (a == s.app) Accent.copy(alpha = 0.2f) else Color.Transparent, RoundedCornerShape(12.dp))
                    .padding(4.dp, 14.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                    Text(a.icon, fontSize = 28.sp)
                    Text(stringResource(a.title), fontSize = 13.sp, maxLines = 1)
                }
            }
        }
    }
}

@Composable
private fun ColumnScope.FmScreen(s: RadioState) {
    Panes(1f, {
        Dial(s)
        FlowRow(Modifier.padding(horizontal = 12.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            for (m in Mode.entries) FilterChip(s.mode == m, { Radio.setMode(m) }, { Text(m.name, fontSize = 13.sp) })
        }
        Meter(s)
        if (s.mode == Mode.WFM) RdsText()
    }, { if (wide()) Box(Modifier.verticalScroll(rememberScrollState())) { RewindControls(s) } }) { RewindPane(s) }
}

/** Name and text of the station. The room is always kept, so that the spectrum does not jump; lying down it is at one side and there is no need. */
@Composable
private fun RdsText() {
    val m by Feeds.rds.collectAsStateWithLifecycle()
    if (wide() && m == null) return
    Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp)) {
        Text(listOfNotNull(m?.text("ps"), stringResource(R.string.traffic).takeIf { m?.optBoolean("ta") == true }).joinToString("  "), color = Accent, fontSize = 18.sp, maxLines = 1)
        Text(m?.text("rt").orEmpty(), fontSize = 13.sp, minLines = 2, maxLines = 2)
    }
}

@Composable
fun Spectrum(s: RadioState, onTap: ((Double) -> Unit)? = null) =
    AndroidView(::SpectrumView, Modifier.fillMaxSize().clipToBounds()) { it.onTap = onTap; s.phase; it.invalidate() }

@Composable
fun Dial(s: RadioState) {
    var editing by remember { mutableStateOf(false) }
    Row(Modifier.fillMaxWidth().padding(4.dp), Arrangement.SpaceBetween, Alignment.CenterVertically) {
        TextButton({ Radio.tune(s.vfo - s.step) }) { Text("−", fontSize = 30.sp) }
        Text(
            String.format(Locale.US, if (s.step < 1000) "%.4f" else if (s.step % 1000 != 0) "%.5f" else "%.3f", s.vfo / 1e6) + " MHz",
            Modifier.clickable { editing = true }.padding(vertical = 8.dp), fontSize = if (wide()) 23.sp else 30.sp, fontFamily = FontFamily.Monospace,
        )
        TextButton({ Radio.tune(s.vfo + s.step) }) { Text("+", fontSize = 30.sp) }
    }
    if (!editing) return
    var text by remember { mutableStateOf("") }
    val hz = text.replace(',', '.').toDoubleOrNull()?.times(1e6)?.takeIf { it in s.lowest..s.highest }
    fun accept() { if (hz != null) { Radio.tune(hz); editing = false } }
    AlertDialog(
        onDismissRequest = { editing = false },
        confirmButton = { TextButton(::accept, enabled = hz != null) { Text(stringResource(R.string.tune)) } },
        dismissButton = { TextButton({ editing = false }) { Text(stringResource(R.string.cancel)) } },
        title = { Text(stringResource(R.string.frequency)) },
        text = {
            OutlinedTextField(
                text, { text = it }, singleLine = true, placeholder = { Text(String.format(Locale.US, "%.4f", s.vfo / 1e6)) },
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal, imeAction = ImeAction.Go),
                keyboardActions = KeyboardActions(onGo = { accept() }),
            )
        },
    )
}

/** Channel level, stereo and the health of the chain: DSP load, samples lost, audio gaps. */
@Composable
fun Meter(s: RadioState) {
    val status by produceState(DoubleArray(8).also { it[4] = -130.0 }, s.phase) {
        while (s.phase == Phase.RUNNING) {
            value = DoubleArray(8).also(Native::status)
            delay(150)
        }
    }
    val level = if (s.phase == Phase.RUNNING) status[4] else -130.0
    Column(Modifier.padding(horizontal = 16.dp, vertical = 4.dp)) {
        Box(Modifier.fillMaxWidth().height(6.dp).background(Color(0xFF1B2740))) {
            val open = status[3] != 0.0
            Box(Modifier.fillMaxWidth(((level + 90) / 90).toFloat().coerceIn(0f, 1f)).fillMaxHeight().background(if (open) Accent else Color.Gray))
        }
        Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) {
            Text(String.format(Locale.US, "%.0f dBFS", level), fontSize = 12.sp)
            if (status[2] != 0.0 && s.phase == Phase.RUNNING) Text(stringResource(R.string.stereo), fontSize = 12.sp, color = Accent)
            val load = (status[5] * 100).roundToInt()
            val fine = status[6] == 0.0 && status[7] == 0.0
            Text(if (wide() && fine) "DSP $load %" else stringResource(R.string.stats, load, status[6].toLong(), status[7].toInt()), fontSize = 12.sp)
        }
    }
}

@Composable
fun Setting(name: String, value: String, content: @Composable () -> Unit) {
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text(name, Modifier.width(92.dp), fontSize = 13.sp)
        Box(Modifier.weight(1f)) { content() }
        Text(value, Modifier.width(64.dp).padding(start = 8.dp), fontSize = 13.sp)
    }
}

@Composable
private fun LanguageSetting() {
    val activity = LocalActivity.current ?: return
    val now = Language.of(activity)
    Setting("🌐 " + stringResource(R.string.language), "") {
        FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            for ((tag, name) in listOf("" to stringResource(R.string.language_phone)) + Language.ALL) FilterChip(now == tag, { Language.set(activity, tag) }, { Text(name) })
        }
    }
}

@Composable
private fun Settings(s: RadioState, modifier: Modifier) = Column(modifier.background(Colors.surface).verticalScroll(rememberScrollState()).padding(16.dp, 8.dp)) {
    val auto = stringResource(R.string.auto)
    val off = stringResource(R.string.off)
    if (s.app == AppId.FM) Setting(stringResource(R.string.bandwidth), "") {
        FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            for (b in s.mode.bandwidths) {
                FilterChip(s.bandwidth == b, { Radio.setBandwidth(b) }, { Text(if (b % 1000 == 0) "${b / 1000}k" else String.format(Locale.US, "%.1fk", b / 1000.0)) })
            }
        }
    }
    if (s.app == AppId.FM) RewindSetting()
    if (s.gains.isNotEmpty()) {                         // position 0 = automatic, then the steps of the tuner
        val at = if (s.gain < 0) 0 else 1 + s.gains.indices.minBy { abs(s.gains[it] - s.gain) }
        Setting(stringResource(R.string.gain), if (at == 0) auto else String.format(Locale.US, "%.1f dB", s.gains[at - 1] / 10.0)) {
            Slider(at.toFloat(), { v ->
                val k = v.roundToInt()
                if (k != at) Radio.setGain(if (k == 0) -1 else s.gains[k - 1])
            }, valueRange = 0f..s.gains.size.toFloat())
        }
    }
    if (s.app == AppId.FM) Setting(stringResource(R.string.squelch), s.squelch?.let { "$it dB" } ?: off) {
        Slider((s.squelch ?: -100).toFloat(), { v -> Radio.setSquelch(v.roundToInt().takeIf { it > -100 }) }, valueRange = -100f..-10f)
    }
    if (!s.demo) {
        Setting(stringResource(R.string.ppm), "${s.ppm} ppm") {
            Row {
                TextButton({ Radio.setPpm(s.ppm - 1) }) { Text("−") }
                TextButton({ Radio.setPpm(s.ppm + 1) }) { Text("+") }
            }
        }
        Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween, Alignment.CenterVertically) {
            Text(stringResource(R.string.bias), fontSize = 13.sp)
            Switch(s.bias, Radio::setBias, enabled = s.phase == Phase.RUNNING)
        }
    }
    LanguageSetting()
}
