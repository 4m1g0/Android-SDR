package org.lizardapps.sdr.ui

import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.util.Locale
import kotlin.math.abs
import org.lizardapps.sdr.Bookmark
import org.lizardapps.sdr.Bookmarks
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.R
import org.lizardapps.sdr.Radio
import org.lizardapps.sdr.RadioState
import org.lizardapps.sdr.text

/** The saved stations in a strip. A tap tunes one; a tap on the one that is tuned renames or deletes it. */
@Composable
fun BookmarkRow(s: RadioState) {
    val context = LocalContext.current
    remember { Bookmarks.load(context) }
    val rds by Feeds.rds.collectAsStateWithLifecycle()
    var editing by remember { mutableStateOf<Bookmark?>(null) }
    fun tuned(b: Bookmark) = abs(b.freq - s.vfo) < 1 && b.mode == s.mode
    Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal = 12.dp).testTag("bookmarks"), Arrangement.spacedBy(8.dp)) {
        if (Bookmarks.list.none(::tuned)) SmallChip(stringResource(R.string.bm_save)) {
            val name = rds?.text("ps")?.trim()?.takeIf { it.isNotEmpty() } ?: String.format(Locale.US, "%.3f", s.vfo / 1e6)
            Bookmarks.put(context, Bookmark(name, s.vfo, s.mode, s.bandwidth))
        }
        for (b in Bookmarks.list) SmallChip(b.name, tuned(b)) {
            if (tuned(b)) editing = b else {
                Radio.setMode(b.mode)
                Radio.setBandwidth(b.bandwidth)
                Radio.tune(b.freq)
            }
        }
    }
    val b = editing ?: return
    var name by remember(b) { mutableStateOf(b.name) }
    AlertDialog(
        onDismissRequest = { editing = null },
        confirmButton = { TextButton({ Bookmarks.put(context, b.copy(name = name.trim()), b); editing = null }, enabled = name.isNotBlank()) { Text(stringResource(R.string.accept)) } },
        dismissButton = { TextButton({ Bookmarks.put(context, null, b); editing = null }) { Text(stringResource(R.string.bm_delete)) } },
        title = { Text(stringResource(R.string.bm_edit)) },
        text = { OutlinedTextField(name, { name = it }, singleLine = true) },
    )
}
