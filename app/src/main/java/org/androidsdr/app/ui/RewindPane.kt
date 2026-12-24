package org.androidsdr.app.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.FilterChip
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.androidsdr.app.Phase
import org.androidsdr.app.R
import org.androidsdr.app.RadioState
import org.androidsdr.app.Rewind
import org.androidsdr.app.RewindState
import org.androidsdr.app.Saving
import java.util.Locale
import kotlin.math.roundToInt

/** The spectrum of the radio with its time machine under it. Lying down the buttons go to the side, see [RewindControls]. */
@Composable
fun RewindPane(s: RadioState) = Column {
    val r by Rewind.state.collectAsStateWithLifecycle()
    Box(Modifier.weight(1f).fillMaxWidth()) { Spectrum(s) }
    if (s.phase == Phase.RUNNING && r.ready)
        TimeBar(r.from, r.to, r.at, r.playing, r.marks + listOfNotNull(r.loopStart, r.loop?.first, r.loop?.second), Rewind::seek, Rewind::play, Rewind::live)
    if (!wide()) RewindControls(s)
}

/** What it is, how much there is, and the buttons. */
@Composable
fun RewindControls(s: RadioState) = Column(Modifier.fillMaxWidth()) {
    val r by Rewind.state.collectAsStateWithLifecycle()
    var saving by rememberSaveable { mutableStateOf(false) }
    LaunchedEffect(s.phase) { if (s.phase != Phase.RUNNING) saving = false }
    if (r.minutes == 0) return@Column
    if (s.phase != Phase.RUNNING || !r.ready) {
        if (r.error != 0) Note(stringResource(if (r.error == 1) R.string.rewind_no_space else R.string.rewind_failed, size(Rewind.bytes(r.minutes))))
        else Note(stringResource(R.string.rewind_idle, r.minutes))
        return@Column
    }
    val note = when (r.saving) {
        Saving.YES -> stringResource(R.string.rewind_saving, (r.progress * 100).roundToInt())
        Saving.DONE -> stringResource(R.string.rewind_saved, r.folder)
        Saving.FAILED -> stringResource(R.string.rewind_not_saved)
        Saving.NO -> if (r.hint) stringResource(R.string.rewind_hint) else if (r.at != null) stringResource(R.string.rewind_past, clock((r.to - r.at!!) / 1000)) else stringResource(R.string.rewind_live, clock((r.to - r.from) / 1000))
    }
    if (!wide()) Note(note)
    FlowRow(Modifier.fillMaxWidth().padding(horizontal = 12.dp), Arrangement.spacedBy(6.dp)) {
        Chip("⏪ 10 s") { Rewind.step(-10) }
        if (r.at == null) Chip("⏪ 1 min") { Rewind.step(-60) }
        else {
            Chip("10 s ⏩") { Rewind.step(10) }
            Chip(stringResource(if (r.loop != null) R.string.rewind_loop_end else if (r.loopStart != null) R.string.rewind_loop_to else R.string.rewind_loop), r.loop != null || r.loopStart != null, Rewind::loop)
        }
        if (r.saving == Saving.YES) Chip(stringResource(R.string.cancel)) { Rewind.cancelSave() } else Chip(stringResource(R.string.rewind_save)) { saving = true }
    }
    if (wide()) Note(note)                              // there the room is short, and the buttons matter more
    if (saving) SaveDialog(s, r) { saving = false }
}

private fun clock(seconds: Long) = String.format(Locale.US, "%d:%02d", seconds / 60, seconds % 60)

@Composable
private fun Note(text: String) = Text(text, Modifier.padding(horizontal = 16.dp, vertical = 2.dp), color = Accent, fontSize = 13.sp)

@Composable
private fun Chip(text: String, selected: Boolean = false, onClick: () -> Unit) = FilterChip(selected, onClick, { Text(text, fontSize = 13.sp) })

private fun size(bytes: Long) = if (bytes < 1_000_000_000) "${bytes / 1_000_000} MB" else String.format(Locale.getDefault(), "%.1f GB", bytes / 1e9)

/** What to save is fixed when it opens: time goes on. */
@Composable
private fun SaveDialog(s: RadioState, r: RewindState, onClose: () -> Unit) {
    val first = rememberSaveable { longArrayOf(r.loop?.first ?: 0, r.loop?.second ?: 0, r.at ?: 0, r.to, r.from) }
    val (loopFrom, loopTo, at, to, from) = first
    var what by rememberSaveable { mutableStateOf(if (loopTo > loopFrom) 0 else if (at > 0) 1 else 4) }
    var iq by rememberSaveable { mutableStateOf(false) }
    val stretch = when (what) { 0 -> loopFrom to loopTo; 1 -> at to to; 2 -> from to at; 3 -> from to to; else -> maxOf(from, to - 60_000) to to }
    val seconds = (stretch.second - stretch.first) / 1000
    AlertDialog(
        onDismissRequest = onClose,
        confirmButton = { TextButton({ Rewind.save(stretch.first, stretch.second, iq); onClose() }) { Text(stringResource(R.string.rewind_save)) } },
        dismissButton = { TextButton(onClose) { Text(stringResource(R.string.cancel)) } },
        title = { Text(stringResource(R.string.rewind_save)) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(6.dp)) {
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    if (loopTo > loopFrom) Chip(stringResource(R.string.rewind_the_loop), what == 0) { what = 0 }
                    if (at > 0) {
                        Chip(stringResource(R.string.rewind_from_here), what == 1) { what = 1 }
                        Chip(stringResource(R.string.rewind_to_here), what == 2) { what = 2 }
                    } else Chip(stringResource(R.string.rewind_last_minute), what == 4) { what = 4 }
                    Chip(stringResource(R.string.rewind_all), what == 3) { what = 3 }
                }
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Chip(stringResource(R.string.rewind_audio), !iq) { iq = false }
                    Chip(stringResource(R.string.rewind_iq), iq) { iq = true }
                }
                val station = String.format(Locale.US, "%.4f MHz %s", s.vfo / 1e6, s.mode)
                Text(listOfNotNull(station.takeIf { !iq }, clock(seconds), size(seconds * if (iq) 2L * s.rate else 192_000L)).joinToString(" · "))
                Text(stringResource(if (iq) R.string.rewind_iq_info else R.string.rewind_audio_info), fontSize = 13.sp)
            }
        },
    )
}

/** Any other number. It is taken when it is complete, because the change empties the tape. */
@Composable
private fun Minutes(now: Int) {
    var text by rememberSaveable(now) { mutableStateOf(if (now == 0) "" else "$now") }
    val focus = LocalFocusManager.current
    val wanted = text.toIntOrNull()?.takeIf { it in 1..Rewind.MOST }
    val take = { if (wanted != null) { focus.clearFocus(); if (wanted != now) Rewind.setMinutes(wanted) } }
    Row(verticalAlignment = Alignment.CenterVertically) {
        OutlinedTextField(text, { t -> text = t.filter { it in '0'..'9' }.take(3) }, Modifier.width(112.dp).testTag("minutes"), singleLine = true, isError = text.isNotEmpty() && wanted == null,
            label = { Text(stringResource(R.string.rewind_minutes, Rewind.MOST), fontSize = 11.sp, maxLines = 1) },
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number, imeAction = ImeAction.Done), keyboardActions = KeyboardActions { take() })
        if (wanted != null && wanted != now) TextButton(take) { Text("OK") }
    }
}

/** For the settings of the radio. */
@Composable
fun RewindSetting() {
    val r by Rewind.state.collectAsStateWithLifecycle()
    Setting(stringResource(R.string.rewind), "") {
        Column {
            FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                for (m in Rewind.MINUTES) Chip(if (m == 0) stringResource(R.string.off) else "$m min", r.minutes == m) { Rewind.setMinutes(m) }
                Minutes(r.minutes)
            }
            if (r.minutes > 0) Text(stringResource(R.string.rewind_size, size(Rewind.bytes(r.minutes))), fontSize = 12.sp)
        }
    }
}
