package org.androidsdr.app.ui

import android.content.ClipData
import android.content.ContentUris
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedButton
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
import androidx.compose.ui.layout.layout
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.util.Locale
import kotlin.math.roundToInt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.androidsdr.app.Phase
import org.androidsdr.app.R
import org.androidsdr.app.RadioState
import org.androidsdr.app.Rewind
import org.androidsdr.app.RewindState
import org.androidsdr.app.Saving

/** The spectrum of the radio with its time machine under it. */
@Composable
fun RewindPane(s: RadioState) = Column {
    Box(Modifier.weight(1f).fillMaxWidth()) { Spectrum(s) }
    TimeMachine(s)
}

/** Lying down, the side column has room for the sentence that says what is being heard; the time machine itself stays under the spectrum. */
@Composable
fun RewindControls(s: RadioState) {
    val r by Rewind.state.collectAsStateWithLifecycle()
    if (!wide() || r.minutes == 0 || s.phase != Phase.RUNNING || !r.ready) return
    if (r.hint) Note(stringResource(R.string.rewind_hint))
}

/** One block: what it is and how much it has, the time line, the buttons to move and the one to save. */
@Composable
private fun TimeMachine(s: RadioState) = Column(Modifier.fillMaxWidth().background(Colors.surface).padding(vertical = 4.dp).testTag("machine")) {
    val r by Rewind.state.collectAsStateWithLifecycle()
    val context = LocalContext.current
    var saving by rememberSaveable { mutableStateOf(false) }
    var file by rememberSaveable { mutableStateOf<String?>(null) }          // the last one saved, until it is dismissed
    var where by rememberSaveable { mutableStateOf<String?>(null) }
    LaunchedEffect(s.phase) { if (s.phase != Phase.RUNNING) saving = false }
    LaunchedEffect(r.saving) {
        if (r.saving == Saving.YES) where = null
        if (r.saving == Saving.DONE) {
            file = withContext(Dispatchers.IO) { newest(context, r.folder) }?.toString()
            where = r.folder
        }
    }
    val running = s.phase == Phase.RUNNING && r.ready
    if (r.minutes == 0) Row(Modifier.fillMaxWidth().padding(horizontal = 12.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        Title(stringResource(R.string.rewind_off), Modifier.weight(1f))
        Button({ Rewind.setMinutes(Rewind.DEFAULT) }) { Text(stringResource(R.string.rewind_switch_on), maxLines = 1) }
    } else if (!running) Title(
        if (r.error != 0) stringResource(if (r.error == 1) R.string.rewind_no_space else R.string.rewind_failed, size(Rewind.bytes(r.minutes)))
        else stringResource(R.string.rewind_idle, r.minutes), Modifier.padding(horizontal = 12.dp),
    ) else {
        val kept = (r.to - r.from) / 1000
        val state = if (r.at != null) stringResource(R.string.rewind_past, clock((r.to - r.at!!) / 1000))
            else if (kept < 60) stringResource(R.string.rewind_last_s, kept.toInt()) else stringResource(R.string.rewind_last_min, (kept / 60).toInt())
        val line: @Composable (Modifier) -> Unit = { m ->
            TimeBar(r.from, r.to, r.at, r.playing, r.marks + listOfNotNull(r.loopStart, r.loop?.first, r.loop?.second), Rewind::seek, Rewind::play, Rewind::live, m)
        }
        val save: @Composable () -> Unit = {
            if (r.saving == Saving.YES) FilledTonalButton({ Rewind.cancelSave() }) { Text(stringResource(R.string.cancel), maxLines = 1) }
            else Button({ saving = true }, Modifier.testTag("save"), contentPadding = PaddingValues(horizontal = 14.dp)) {
                Text("💾", Modifier.padding(end = 6.dp))
                Text(stringResource(if (r.loop != null) R.string.rewind_save_loop else R.string.rewind_save), maxLines = 1)
            }
        }
        val buttons: @Composable () -> Unit = {
            Action("⏪ 10 s") { Rewind.step(-10) }
            if (r.at == null) Action("⏪ 1 min") { Rewind.step(-60) }
            else {
                Action("10 s ⏩") { Rewind.step(10) }
                SmallChip(stringResource(if (r.loop != null) R.string.rewind_loop_end else if (r.loopStart != null) R.string.rewind_loop_to else R.string.rewind_loop),
                    r.loop != null || r.loopStart != null, onClick = Rewind::loop)
            }
        }
        if (wide()) {                                   // there the height is short: the button goes beside the line
            Row(Modifier.fillMaxWidth().padding(end = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                line(Modifier.weight(1f))
                save()
            }
            Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal = 12.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
                Title(state, Modifier.widthIn(max = 220.dp))
                buttons()
            }
        } else {
            Row(Modifier.fillMaxWidth().padding(horizontal = 12.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
                Title(state, Modifier.weight(1f))
                save()
            }
            line(Modifier)
            ChipRow { buttons() }
            if (r.hint) Note(stringResource(R.string.rewind_hint))
        }
        if (r.saving == Saving.YES) {
            Note(stringResource(R.string.rewind_saving, (r.progress * 100).roundToInt()))
            LinearProgressIndicator({ r.progress }, Modifier.fillMaxWidth().padding(horizontal = 12.dp))
        }
        if (r.saving == Saving.FAILED) Note(stringResource(R.string.rewind_not_saved))
        if (saving) SaveDialog(s, r) { saving = false }
    }
    where?.let { w ->
        Row(Modifier.fillMaxWidth().padding(start = 12.dp, end = 4.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.rewind_saved, w), Modifier.weight(1f), color = Accent, fontSize = 12.sp)
            file?.let { f -> TextButton({ share(context, Uri.parse(f)) }) { Text(stringResource(R.string.rewind_share)) } }
            TextButton({ where = null }) { Text(stringResource(R.string.accept)) }
        }
    }
}

@Composable
private fun Title(under: String, modifier: Modifier) = Column(modifier) {
    Text("⏱ " + stringResource(R.string.rewind), fontSize = 14.sp, fontWeight = FontWeight.Bold)
    Text(under, fontSize = 12.sp, color = Dim)
}

@Composable
private fun Action(text: String, onClick: () -> Unit) = OutlinedButton(onClick, Modifier.height(34.dp), contentPadding = PaddingValues(horizontal = 12.dp)) { Text(text, fontSize = 13.sp, maxLines = 1) }

/** The recording just made: [Rewind] tells only the folder. */
private fun newest(c: Context, folder: String): Uri? = runCatching {
    val volume = MediaStore.VOLUME_EXTERNAL_PRIMARY
    val base = if (folder.startsWith(Environment.DIRECTORY_MUSIC)) MediaStore.Audio.Media.getContentUri(volume) else MediaStore.Downloads.getContentUri(volume)
    c.contentResolver.query(base, arrayOf(MediaStore.MediaColumns._ID),
        "${MediaStore.MediaColumns.RELATIVE_PATH} LIKE ? AND ${MediaStore.MediaColumns.DISPLAY_NAME} LIKE ?", arrayOf("$folder%", "%MHz%"), "${MediaStore.MediaColumns._ID} DESC")
        ?.use { if (it.moveToFirst()) ContentUris.withAppendedId(base, it.getLong(0)) else null }
}.getOrNull()

private fun share(c: Context, uri: Uri) {
    val send = Intent(Intent.ACTION_SEND).setType(c.contentResolver.getType(uri) ?: "application/octet-stream").putExtra(Intent.EXTRA_STREAM, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
    send.clipData = ClipData.newRawUri(null, uri)
    c.startActivity(Intent.createChooser(send, null))
}

private fun clock(seconds: Long) = String.format(Locale.US, "%d:%02d", seconds / 60, seconds % 60)

@Composable
private fun Note(text: String) = Text(text, Modifier.padding(horizontal = 12.dp, vertical = 2.dp), color = Accent, fontSize = 12.sp)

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
        confirmButton = { Button({ Rewind.save(stretch.first, stretch.second, iq); onClose() }) { Text(stringResource(R.string.rewind_save)) } },
        dismissButton = { TextButton(onClose) { Text(stringResource(R.string.cancel)) } },
        title = { Text(stringResource(if (what == 0) R.string.rewind_save_loop else R.string.rewind_save)) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(4.dp)) {
                val inside = Modifier.layoutInset()
                ChipRow(inside, stringResource(R.string.rewind_what)) {
                    if (loopTo > loopFrom) SmallChip(stringResource(R.string.rewind_the_loop), what == 0) { what = 0 }
                    if (at > 0) {
                        SmallChip(stringResource(R.string.rewind_from_here), what == 1) { what = 1 }
                        SmallChip(stringResource(R.string.rewind_to_here), what == 2) { what = 2 }
                    } else SmallChip(stringResource(R.string.rewind_last_minute), what == 4) { what = 4 }
                    SmallChip(stringResource(R.string.rewind_all), what == 3) { what = 3 }
                }
                ChipRow(inside, stringResource(R.string.rewind_for)) {
                    SmallChip(stringResource(R.string.rewind_audio), !iq) { iq = false }
                    SmallChip(stringResource(R.string.rewind_iq), iq) { iq = true }
                }
                val station = String.format(Locale.US, "%.4f MHz %s", s.vfo / 1e6, s.mode).takeIf { !iq }
                station?.let { Text(it) }
                Text(stringResource(R.string.rewind_length, clock(seconds), size(seconds * if (iq) 2L * s.rate else 192_000L)))
                Text(stringResource(if (iq) R.string.rewind_iq_info else R.string.rewind_audio_info), fontSize = 13.sp, color = Dim)
            }
        },
    )
}

/** [ChipRow] brings its own side margin, which a dialog already has. */
private fun Modifier.layoutInset() = layout { m, c ->
    val edge = 12.dp.roundToPx()
    val p = m.measure(c.copy(minWidth = c.maxWidth + 2 * edge, maxWidth = c.maxWidth + 2 * edge))
    layout(c.maxWidth, p.height) { p.place(-edge, 0) }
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
                for (m in Rewind.MINUTES) FilterChip(r.minutes == m, { Rewind.setMinutes(m) }, { Text(if (m == 0) stringResource(R.string.off) else "$m min", fontSize = 13.sp) })
                Minutes(r.minutes)
            }
            if (r.minutes > 0) Text(stringResource(R.string.rewind_size, size(Rewind.bytes(r.minutes))), fontSize = 12.sp)
        }
    }
}
