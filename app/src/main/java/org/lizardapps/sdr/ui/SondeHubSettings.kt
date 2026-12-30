package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.lizardapps.sdr.R
import org.lizardapps.sdr.SondeHub
import java.text.DateFormat
import java.util.Date

/** The exchange with sondehub.org: what it is, the two ways, what each one tells, and how it is going. */
@Composable
fun SondeHubDialog(close: () -> Unit) {
    val state by SondeHub.state.collectAsStateWithLifecycle()
    val s = state.settings
    var name by remember { mutableStateOf(s.callsign) }
    AlertDialog(close, confirmButton = { TextButton(close) { Text(stringResource(R.string.close)) } }, title = { Text("SondeHub") }, text = {
        Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(10.dp)) {
            Text(stringResource(R.string.hub_what), fontSize = 13.sp)
            HorizontalDivider()
            Option(stringResource(R.string.hub_show), s.show, "hubShow") { on -> SondeHub.set { it.copy(show = on) }; if (on) SondeHub.refresh() }
            Text(stringResource(R.string.hub_show_help, s.radiusKm), fontSize = 12.sp, color = Dim)
            ChipRow(title = stringResource(R.string.hub_radius)) {
                for (km in listOf(100, 300, 600, 1000)) SmallChip("$km km", s.radiusKm == km) { SondeHub.set { it.copy(radiusKm = km) }; SondeHub.refresh() }
            }
            HorizontalDivider()
            Option(stringResource(R.string.hub_upload), s.upload, "hubUpload", name.isNotBlank()) { on -> SondeHub.set { it.copy(upload = on, callsign = name.trim()) } }
            // SondeHub only takes readings from the programs on its list: said before, and again when it has refused.
            val refused = state.error?.takeIf { it == stringResource(R.string.hub_error_unknown_software) }
            Text(refused ?: stringResource(R.string.hub_admit), fontSize = 12.sp, color = if (refused != null) MaterialTheme.colorScheme.error else Accent)
            OutlinedTextField(name, { text ->
                name = text.take(30)
                SondeHub.set { it.copy(callsign = name.trim(), upload = it.upload && name.isNotBlank()) }       // nothing is sent without a name
            }, Modifier.fillMaxWidth().testTag("hubName"), singleLine = true, label = { Text(stringResource(R.string.hub_name)) })
            Text(stringResource(if (name.isBlank()) R.string.hub_name_needed else R.string.hub_name_public), fontSize = 12.sp, color = Dim)
            Option(stringResource(R.string.hub_position), s.sharePosition, "hubPosition", s.upload) { on -> SondeHub.set { it.copy(sharePosition = on) } }
            Text(stringResource(R.string.hub_published), fontSize = 12.sp, color = Dim)
            HorizontalDivider()
            Text(stringResource(R.string.hub_state), fontWeight = FontWeight.Medium)
            if (state.busy) LinearProgressIndicator(Modifier.fillMaxWidth())
            val last = state.fetched?.let { DateFormat.getTimeInstance().format(Date(it)) }
            Text(if (!s.show && !s.upload) stringResource(R.string.hub_off) else buildList {
                if (s.show) add(if (last == null) stringResource(R.string.hub_never) else stringResource(R.string.hub_fetched, last, state.targets.size))
                if (s.upload) add(stringResource(R.string.hub_sent, state.uploaded))
            }.joinToString("\n"), fontSize = 13.sp)
            state.error?.takeIf { it != refused }?.let { Text(stringResource(R.string.hub_error, it), fontSize = 13.sp, color = MaterialTheme.colorScheme.error) }
        }
    })
}

@Composable
private fun Option(label: String, on: Boolean, tag: String, enabled: Boolean = true, set: (Boolean) -> Unit) =
    Row(Modifier.fillMaxWidth().padding(vertical = 2.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        Text(label, Modifier.weight(1f), fontWeight = FontWeight.Medium, fontSize = 14.sp)
        Switch(on, set, Modifier.testTag(tag), enabled = enabled || on)
    }
