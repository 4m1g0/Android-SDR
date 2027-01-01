package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.heightIn
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.draw.clip
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.FlowRowScope
import androidx.compose.foundation.BorderStroke
import androidx.activity.compose.BackHandler
import android.app.Activity
import androidx.activity.compose.LocalActivity
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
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
import androidx.compose.ui.res.stringArrayResource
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
import org.lizardapps.sdr.Language
import org.lizardapps.sdr.AppId
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.Lora
import org.lizardapps.sdr.Mode
import org.lizardapps.sdr.Native
import org.lizardapps.sdr.Phase
import org.lizardapps.sdr.R
import org.lizardapps.sdr.Radio
import org.lizardapps.sdr.RadioState
import org.lizardapps.sdr.text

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
    var folded by rememberSaveable { mutableStateOf("") }          // upright, the applications whose first steps were put away
    var unfolded by rememberSaveable { mutableStateOf("") }        // lying down they start folded: these were opened

    Surface(Modifier.fillMaxSize(), color = Colors.background) {
        Column(Modifier.safeDrawingPadding()) {
            val wide = wide()
            if (wide) Row(Modifier.fillMaxWidth().padding(end = 12.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
                AppMenu(s)
                Controls(s, onUsb) { settings = !settings }
            } else AppMenu(s)
            Box(Modifier.weight(1f).fillMaxWidth().testTag("content")) {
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
                if (settings) Settings(s, Modifier.align(if (wide) Alignment.TopEnd else Alignment.BottomCenter).then(if (wide) Modifier.width(SIDE).fillMaxHeight() else Modifier.fillMaxWidth())) { settings = false }
            }
            // Its own room under the application, never over it. The calculator of antennas needs no receiver, and the satellites say their own.
            // What has gone wrong is always said.
            val failed = s.error != null || s.message != R.string.idle && s.message != R.string.starting
            val needed = s.app != AppId.ANTENNA && s.app != AppId.SAT && (s.app != AppId.LORA || lora.packets.isEmpty())
            if (s.phase != Phase.RUNNING && (s.error != null || needed && !settings)) {        // the settings need the room
                val name = "," + s.app.name + ","
                val open = if (wide) name in unfolded else name !in folded
                Start(s, failed, open) { if (wide) unfolded = if (open) unfolded.replace(name, "") else unfolded + name else folded = if (open) folded + name else folded.replace(name, "") }
            }
            if (!wide) Row(Modifier.fillMaxWidth().padding(12.dp, 8.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) { Controls(s, onUsb) { settings = !settings } }
        }
    }
}

/** What to do when nothing is running: the steps, what this application needs, and the demo. Folded, it is one line. */
@Composable
private fun Start(s: RadioState, failed: Boolean, open: Boolean, toggle: () -> Unit) =
    Surface(Modifier.fillMaxWidth().padding(8.dp, 2.dp).testTag("start"), RoundedCornerShape(12.dp), Colors.surface, border = BorderStroke(1.dp, Accent.copy(alpha = 0.4f))) {
        Column(Modifier.heightIn(max = if (wide()) 160.dp else 230.dp).verticalScroll(rememberScrollState()).padding(horizontal = 12.dp)) {
            val starting = s.phase == Phase.STARTING
            Row(Modifier.fillMaxWidth().clickable(!starting, onClick = toggle).padding(vertical = 7.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(if (starting) stringResource(R.string.starting) else if (failed) s.error ?: stringResource(s.message) else stringResource(R.string.home_start), Modifier.weight(1f),
                    fontSize = 13.sp, fontWeight = FontWeight.Bold, color = if (failed) Warn else Color.White)
                if (!starting) Text(stringResource(if (open) R.string.home_hide else R.string.home_show), Modifier.padding(start = 8.dp), fontSize = 12.sp, color = Accent)
            }
            if (starting || !open) return@Column
            Text(stringResource(R.string.home_steps, stringResource(R.string.usb)), fontSize = 12.sp, lineHeight = 16.sp)
            Text(stringResource(need(s.app)), Modifier.padding(vertical = 4.dp), fontSize = 12.sp, lineHeight = 16.sp, color = Accent)
            if (s.app.demo) Row(Modifier.padding(bottom = 6.dp), Arrangement.spacedBy(10.dp), Alignment.CenterVertically) {
                OutlinedButton({ Radio.startDemo() }) { Text(stringResource(R.string.home_try_demo), fontSize = 13.sp) }
                Text(stringResource(R.string.home_demo_what), Modifier.weight(1f), fontSize = 11.sp, lineHeight = 14.sp, color = Dim)
            } else Text(stringResource(R.string.home_no_demo), Modifier.padding(bottom = 8.dp), fontSize = 11.sp, color = Dim)
        }
    }

private fun need(a: AppId) = when (a) {
    AppId.FM -> R.string.home_need_fm; AppId.SWEEP -> R.string.home_need_sweep; AppId.SCANNER -> R.string.home_need_scanner; AppId.ADSB -> R.string.home_need_adsb
    AppId.AIS -> R.string.home_need_ais; AppId.TETRA -> R.string.home_need_tetra; AppId.DMR -> R.string.home_need_dmr; AppId.LORA -> R.string.home_need_lora
    AppId.ANTENNA -> R.string.home_need_antenna; AppId.APRS -> R.string.home_need_aprs; AppId.SONDE -> R.string.home_need_sonde; AppId.ISM -> R.string.home_need_ism
    AppId.SAT -> R.string.home_need_sat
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

/** What each application is for, in words for who does not know what ADS-B or TETRA are. */
private fun purpose(a: AppId) = when (a) {
    AppId.FM -> R.string.home_fm; AppId.SWEEP -> R.string.home_sweep; AppId.SCANNER -> R.string.home_scanner; AppId.ADSB -> R.string.home_adsb; AppId.AIS -> R.string.home_ais
    AppId.TETRA -> R.string.home_tetra; AppId.DMR -> R.string.home_dmr; AppId.LORA -> R.string.home_lora; AppId.ANTENNA -> R.string.home_antenna; AppId.APRS -> R.string.home_aprs
    AppId.SONDE -> R.string.home_sonde; AppId.ISM -> R.string.home_ism; AppId.SAT -> R.string.home_sat
}

private val GROUPS = listOf(
    R.string.home_listen to listOf(AppId.FM, AppId.SCANNER, AppId.DMR, AppId.TETRA),
    R.string.home_maps to listOf(AppId.ADSB, AppId.AIS, AppId.APRS, AppId.SONDE, AppId.SAT),
    R.string.home_data to listOf(AppId.LORA, AppId.ISM),
    R.string.home_tools to listOf(AppId.SWEEP, AppId.ANTENNA),
)

/** The application in use; a tap shows all of them. Not a lazy list: all of them exist at once. */
@Composable
private fun AppMenu(s: RadioState) {
    var open by rememberSaveable { mutableStateOf(false) }
    TextButton({ open = true }, Modifier.padding(horizontal = 4.dp).testTag("apps")) {
        Text("${s.app.icon}  ${stringResource(s.app.title)}  ▾", fontSize = 18.sp)
    }
    if (!open) return
    Dialog({ open = false }, DialogProperties(usePlatformDefaultWidth = false)) {
        val wide = wide()
        @Composable fun item(a: AppId, modifier: Modifier) = Row(
            modifier.clip(RoundedCornerShape(10.dp)).background(if (a == s.app) Accent.copy(alpha = 0.2f) else Color.White.copy(alpha = 0.04f)).clickable { open = false; Radio.open(a) }.padding(6.dp, 5.dp),
            Arrangement.spacedBy(6.dp),
        ) {
            Text(a.icon, fontSize = 20.sp)
            Column {
                Text(stringResource(a.title), fontSize = 13.sp, fontWeight = FontWeight.Bold, maxLines = 1)
                Text(stringResource(purpose(a)), fontSize = 11.sp, lineHeight = 13.sp, color = Dim)
            }
        }
        @Composable fun head(name: Int) = Text(stringResource(name), Modifier.padding(4.dp, 6.dp, 4.dp, 0.dp), fontSize = 12.sp, fontWeight = FontWeight.Bold, color = Accent)
        Column(Modifier.fillMaxWidth(if (wide) 0.97f else 0.95f).background(Colors.surface, RoundedCornerShape(16.dp)).verticalScroll(rememberScrollState()).padding(8.dp), Arrangement.spacedBy(5.dp)) {
            if (wide) Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                for ((name, apps) in GROUPS) Column(Modifier.weight(1f), Arrangement.spacedBy(5.dp)) {
                    head(name)
                    for (a in apps) item(a, Modifier.fillMaxWidth())
                }
            } else for ((name, apps) in GROUPS) {
                head(name)
                for (pair in apps.chunked(2)) Row(Modifier.height(IntrinsicSize.Min), Arrangement.spacedBy(6.dp)) {
                    for (a in pair) item(a, Modifier.weight(1f).fillMaxHeight())
                    if (pair.size == 1) Box(Modifier.weight(1f))
                }
            }
        }
    }
}

@Composable
private fun ColumnScope.FmScreen(s: RadioState) {
    Panes(1f, {
        Dial(s)
        ChipRow { for (m in Mode.entries) SmallChip(m.name, s.mode == m) { Radio.setMode(m) } }
        Meter(s)
        if (s.mode == Mode.WFM) RdsText()
        BookmarkRow(s)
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
        val kinds = stringArrayResource(R.array.rds_pty)
        val more = listOfNotNull(m?.optInt("pty")?.let { kinds.getOrNull(it) }?.takeIf { it.isNotEmpty() }, m?.text("clock"))
        if (more.isNotEmpty()) Text(more.joinToString(" · "), fontSize = 12.sp, color = Dim, maxLines = 1)
    }
}

@Composable
fun Spectrum(s: RadioState, marks: List<SpectrumView.Mark>? = null, still: Boolean = false, onTap: ((Double) -> Unit)? = null) =
    AndroidView(::SpectrumView, Modifier.fillMaxSize().clipToBounds()) { it.onTap = onTap; it.marks = marks; it.still = still; s.phase; it.invalidate() }

@Composable
fun Dial(s: RadioState, small: Boolean = wide(), modifier: Modifier = Modifier) {
    var editing by remember { mutableStateOf(false) }
    Row(modifier.fillMaxWidth().padding(horizontal = 4.dp, vertical = if (small) 0.dp else 4.dp), Arrangement.SpaceBetween, Alignment.CenterVertically) {
        TextButton({ Radio.tune(s.vfo - s.step) }) { Text("−", fontSize = 30.sp) }
        Column(Modifier.clickable { editing = true }.padding(vertical = 4.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(String.format(Locale.US, if (s.step < 1000) "%.4f" else if (s.step % 1000 != 0) "%.5f" else "%.3f", s.vfo / 1e6) + " MHz",
                fontSize = if (small) 23.sp else 30.sp, fontFamily = FontFamily.Monospace)
            if (!small) Text(stringResource(R.string.home_dial), fontSize = 10.sp, lineHeight = 12.sp, color = Dim)     // lying down there is no height to spare
        }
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
    var asked by remember { mutableStateOf(false) }
    Column(Modifier.padding(horizontal = 16.dp, vertical = 4.dp)) {
        Box(Modifier.fillMaxWidth().height(6.dp).background(Color(0xFF1B2740))) {
            val open = status[3] != 0.0
            Box(Modifier.fillMaxWidth(((level + 90) / 90).toFloat().coerceIn(0f, 1f)).fillMaxHeight().background(if (open) Accent else Color.Gray))
        }
        Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) {
            Text(String.format(Locale.US, "%.0f dBFS", level), fontSize = 12.sp)
            if (status[2] != 0.0 && s.phase == Phase.RUNNING) Text(stringResource(R.string.stereo), fontSize = 12.sp, color = Accent)
            val fine = status[6] == 0.0 && status[7] == 0.0
            if (s.phase == Phase.RUNNING) Text(stringResource(if (fine) R.string.home_ok else R.string.home_losses) + " ⓘ", Modifier.clickable { asked = true }, fontSize = 12.sp, color = if (fine) Dim else Warn)
        }
        val numbers = stringResource(R.string.stats, (status[5] * 100).roundToInt(), status[6].toLong(), status[7].toInt())
        if (s.phase == Phase.RUNNING && (status[6] != 0.0 || status[7] != 0.0)) Text(numbers, fontSize = 11.sp, color = Dim)
        if (asked) HelpDialog(stringResource(R.string.channel), numbers + "\n\n" + stringResource(R.string.home_stats_help)) { asked = false }
    }
}

/** The name of a setting; with [help], a tap explains it. */
@Composable
private fun Name(name: String, help: String?, modifier: Modifier = Modifier) {
    var asked by remember { mutableStateOf(false) }
    Text(if (help != null) "$name ⓘ" else name, modifier.clickable(help != null) { asked = true }.padding(vertical = 4.dp), fontSize = 13.sp)
    if (asked) HelpDialog(name, help.orEmpty()) { asked = false }
}

@Composable
fun Setting(name: String, value: String, help: String? = null, content: @Composable () -> Unit) {
    if (value.isEmpty()) {                  // groups of chips: the whole width, under the name
        Name(name, help)
        content()
    } else Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Name(name, help, Modifier.width(92.dp))
        Box(Modifier.weight(1f)) { content() }
        Text(value, Modifier.width(72.dp).padding(start = 8.dp), fontSize = 14.sp, fontWeight = FontWeight.Bold)
    }
}

/** A setting of chips: they take the whole width, under the name. */
@Composable
private fun Chips(name: String, help: String? = null, content: @Composable FlowRowScope.() -> Unit) {
    Name(name, help)
    ChipRow(Modifier.offset(x = (-12).dp), content = content)          // ChipRow has its own margin, the panel already has one
}

@Composable
private fun LanguageSetting() {
    val activity = LocalActivity.current ?: return
    val now = Language.of(activity)
    Chips("🌐 " + stringResource(R.string.language)) {
        for ((tag, name) in listOf("" to stringResource(R.string.language_phone)) + Language.ALL) SmallChip(name, now == tag) { Language.set(activity, tag) }
    }
}

@Composable
private fun Head(text: String) = Text(text, Modifier.padding(top = 10.dp, bottom = 2.dp), fontSize = 13.sp, fontWeight = FontWeight.Bold, color = Accent)

/** What is of this application, of the receiver and of the phone. Closed with its button or with the key to go back. */
@Composable
private fun Settings(s: RadioState, modifier: Modifier, close: () -> Unit) = Surface(modifier, color = Colors.surface, border = BorderStroke(1.dp, Accent.copy(alpha = 0.3f))) {
    BackHandler(onBack = close)
    Column {
        Row(Modifier.fillMaxWidth().padding(start = 16.dp, end = 8.dp), verticalAlignment = Alignment.CenterVertically) {
            Text("⚙  " + stringResource(s.app.title), Modifier.weight(1f), fontWeight = FontWeight.Bold)
            OutlinedButton(close) { Text(stringResource(R.string.close)) }
        }
        Column(Modifier.verticalScroll(rememberScrollState()).padding(16.dp, 0.dp, 16.dp, 8.dp)) {
            val auto = stringResource(R.string.auto)
            val off = stringResource(R.string.off)
            Head(stringResource(R.string.home_this_app))
            if (s.app == AppId.FM) Chips(stringResource(R.string.bandwidth), stringResource(R.string.home_help_bandwidth)) {
                for (b in s.mode.bandwidths) SmallChip(if (b % 1000 == 0) "${b / 1000}k" else String.format(Locale.US, "%.1fk", b / 1000.0), s.bandwidth == b) { Radio.setBandwidth(b) }
            }
            if (s.gains.isNotEmpty()) {                         // position 0 = automatic, then the steps of the tuner
                val at = if (s.gain < 0) 0 else 1 + s.gains.indices.minBy { abs(s.gains[it] - s.gain) }
                Setting(stringResource(R.string.gain), if (at == 0) auto else String.format(Locale.US, "%.1f dB", s.gains[at - 1] / 10.0), stringResource(R.string.home_help_gain)) {
                    Slider(at.toFloat(), { v ->
                        val k = v.roundToInt()
                        if (k != at) Radio.setGain(if (k == 0) -1 else s.gains[k - 1])
                    }, valueRange = 0f..s.gains.size.toFloat())
                }
            } else Text(stringResource(R.string.home_gain_later), fontSize = 12.sp, color = Dim)
            if (s.app == AppId.FM) Setting(stringResource(R.string.squelch), s.squelch?.let { "$it dB" } ?: off, stringResource(R.string.home_help_squelch)) {
                Slider((s.squelch ?: -100).toFloat(), { v -> Radio.setSquelch(v.roundToInt().takeIf { it > -100 }) }, valueRange = -100f..-10f)
            }
            if (s.app == AppId.FM) {
                Chips(stringResource(R.string.step)) {
                    for (hz in listOf(100, 1_000, 5_000, 12_500, 25_000, 100_000))
                        SmallChip(if (hz < 1000) "$hz Hz" else (if (hz % 1000 == 0) "${hz / 1000}" else "${hz / 1000.0}") + " kHz", s.step == hz) { Radio.setStep(hz) }
                }
                if (s.mode == Mode.WFM) Chips(stringResource(R.string.deemph), stringResource(R.string.deemph_help)) {
                    for (us in listOf(50, 75, 0)) SmallChip(if (us == 0) off else "$us µs", s.deemphasis == us) { Radio.setDeemphasis(us) }
                }
                RewindSetting()
            }
            if (s.app == AppId.SWEEP) {
                val db by Feeds.threshold.collectAsStateWithLifecycle()
                Setting(stringResource(R.string.threshold), "$db dB", stringResource(R.string.threshold_help)) {
                    Slider(db.toFloat(), { v -> if (v.roundToInt() != db) Feeds.setThreshold(v.roundToInt()) }, valueRange = 3f..30f)
                }
            }
            if (!s.demo) {
                Head(stringResource(R.string.home_receiver))
                Setting(stringResource(R.string.ppm), "${s.ppm} ppm", stringResource(R.string.home_help_ppm)) {
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton({ Radio.setPpm(s.ppm - 1) }) { Text("−") }
                        OutlinedButton({ Radio.setPpm(s.ppm + 1) }) { Text("+") }
                    }
                }
                Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween, Alignment.CenterVertically) {
                    Name(stringResource(R.string.bias), stringResource(R.string.home_help_bias), Modifier.weight(1f))
                    Switch(s.bias, Radio::setBias, enabled = s.phase == Phase.RUNNING)
                }
                Text(stringResource(R.string.home_bias_warning), fontSize = 12.sp, color = Warn)
            }
            Head(stringResource(R.string.home_phone))
            LanguageSetting()
            var legal by rememberSaveable { mutableStateOf(false) }
            TextButton({ legal = true }) { Text(stringResource(R.string.legal_title)) }
            if (legal) LegalAgain { legal = false }
        }
    }
}
