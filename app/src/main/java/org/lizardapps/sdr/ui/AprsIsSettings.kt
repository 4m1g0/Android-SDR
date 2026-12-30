package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.lizardapps.sdr.AprsIs
import org.lizardapps.sdr.IsLink
import org.lizardapps.sdr.IsState
import org.lizardapps.sdr.R

/** The button of the APRS map that opens the settings of [org.lizardapps.sdr.AprsIs], with the state of the link in it. */
@Composable
fun AprsIsButton() {
    val state by AprsIs.state.collectAsStateWithLifecycle()
    var open by rememberSaveable { mutableStateOf(false) }
    val s = state.settings
    OutlinedButton({ open = true }, Modifier.testTag("isButton")) {
        Text(when {
            !s.show && !s.upload -> stringResource(R.string.is_button_off)
            state.link == IsLink.REFUSED -> stringResource(R.string.is_button_refused)
            state.link == IsLink.CONNECTING -> stringResource(R.string.is_button_connecting)
            state.link == IsLink.OFF && state.error != null -> stringResource(R.string.is_button_error)
            s.show -> stringResource(R.string.is_button_stations, state.targets.size)
            else -> stringResource(R.string.is_button_on)
        }, maxLines = 1)
    }
    if (open) AprsIsDialog(state) { open = false }
}

/** What it is, what anybody may do (see the others) and, after asking for a licence, what needs one (send). */
@Composable
private fun AprsIsDialog(state: IsState, close: () -> Unit) {
    val s = state.settings
    AlertDialog(close, confirmButton = { TextButton(close) { Text(stringResource(R.string.close)) } }, title = { Text("APRS-IS") }, text = {
        Column(Modifier.testTag("isDialog").verticalScroll(rememberScrollState()), Arrangement.spacedBy(10.dp)) {
            Text(stringResource(R.string.is_what), fontSize = 13.sp)
            HorizontalDivider()
            Switched(stringResource(R.string.is_show), s.show, "isShow") { on -> AprsIs.set { it.copy(show = on) } }
            Note(stringResource(R.string.is_show_help))
            ChipRow(title = stringResource(R.string.is_radius)) {
                for (km in listOf(50, 100, 200, 500)) SmallChip("$km km", s.radiusKm == km) { AprsIs.set { it.copy(radiusKm = km) } }
            }
            HorizontalDivider()
            Text(stringResource(R.string.is_question), fontWeight = FontWeight.Medium, fontSize = 14.sp)
            ChipRow {
                SmallChip(stringResource(R.string.is_yes), s.licensed == true, Modifier.testTag("isYes")) { AprsIs.set { it.copy(licensed = true) } }
                SmallChip(stringResource(R.string.is_no), s.licensed == false, Modifier.testTag("isNo")) { AprsIs.set { it.copy(licensed = false) } }
            }
            when (s.licensed) {
                null -> Note(stringResource(R.string.is_unanswered))
                false -> Text(stringResource(R.string.is_unlicensed), Modifier.testTag("isUnlicensed"), fontSize = 13.sp)
                true -> Sending(state)
            }
            HorizontalDivider()
            Text(stringResource(R.string.is_state), fontWeight = FontWeight.Medium)
            Text(buildList {
                add(stringResource(when (state.link) {
                    IsLink.OFF -> R.string.is_link_off
                    IsLink.CONNECTING -> R.string.is_link_connecting
                    IsLink.READING -> R.string.is_link_reading
                    IsLink.VERIFIED -> R.string.is_link_verified
                    IsLink.REFUSED -> R.string.is_link_refused
                }))
                state.server?.let { add(stringResource(R.string.is_server, it)) }
                if (s.show) add(stringResource(R.string.is_count, state.targets.size))
                if (s.upload || state.uploaded > 0) add(stringResource(R.string.is_sent, state.uploaded))
            }.joinToString("\n"), fontSize = 13.sp)
            state.error?.let { Text(it, fontSize = 13.sp, color = MaterialTheme.colorScheme.error) }
        }
    })
}

/** Only for who says to have a licence: the callsign, its passcode, and what may be sent with them. */
@Composable
private fun Sending(state: IsState) {
    val s = state.settings
    var call by remember { mutableStateOf(s.callsign) }
    var pass by remember { mutableStateOf(s.passcode?.toString().orEmpty()) }
    val valid = AprsIs.valid(call.trim())
    val right = AprsIs.matches(call.trim(), pass.toIntOrNull())
    OutlinedTextField(call, { text ->
        call = text.uppercase().filter { !it.isWhitespace() }.take(9)
        AprsIs.set { it.copy(callsign = call) }
    }, Modifier.fillMaxWidth().testTag("isCall"), singleLine = true, label = { Text(stringResource(R.string.is_callsign)) }, isError = call.isNotEmpty() && !valid,
        keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Characters, autoCorrectEnabled = false, keyboardType = KeyboardType.Ascii))
    if (call.isEmpty()) Note(stringResource(R.string.is_callsign_empty))
    else if (!valid) Wrong(stringResource(R.string.is_callsign_bad))
    else if ('-' !in call) Note(stringResource(R.string.is_callsign_ssid))
    OutlinedTextField(pass, { text ->
        pass = text.filter { it in '0'..'9' }.take(5)
        AprsIs.set { it.copy(passcode = pass.toIntOrNull()) }
    }, Modifier.fillMaxWidth().testTag("isPass"), singleLine = true, label = { Text(stringResource(R.string.is_passcode)) }, isError = pass.isNotEmpty() && valid && !right,
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number))
    if (pass.isEmpty()) Note(stringResource(R.string.is_passcode_empty))
    else if (valid && !right) Wrong(stringResource(R.string.is_passcode_bad))
    Note(stringResource(R.string.is_passcode_help))
    Switched(stringResource(R.string.is_upload), s.upload, "isUpload", right) { on -> AprsIs.set { it.copy(upload = on) } }
    Note(stringResource(R.string.is_upload_help))
    Switched(stringResource(R.string.is_position), s.sharePosition, "isPosition", s.upload) { on -> AprsIs.set { it.copy(sharePosition = on) } }
    Note(stringResource(R.string.is_published))
}

@Composable
private fun Note(text: String) = Text(text, fontSize = 12.sp, color = Dim)

@Composable
private fun Wrong(text: String) = Text(text, fontSize = 12.sp, color = MaterialTheme.colorScheme.error)

@Composable
private fun Switched(label: String, on: Boolean, tag: String, enabled: Boolean = true, set: (Boolean) -> Unit) =
    Row(Modifier.fillMaxWidth().padding(vertical = 2.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        Text(label, Modifier.weight(1f), fontWeight = FontWeight.Medium, fontSize = 14.sp)
        Switch(on, set, Modifier.testTag(tag), enabled = enabled || on)
    }
