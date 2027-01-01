package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.SegmentedButton
import androidx.compose.material3.SegmentedButtonDefaults
import androidx.compose.material3.SingleChoiceSegmentedButtonRow
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import java.time.Instant
import kotlinx.coroutines.launch
import org.lizardapps.sdr.Packet
import org.lizardapps.sdr.Share
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlin.math.abs
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.History
import org.lizardapps.sdr.R
import org.lizardapps.sdr.Radio
import org.lizardapps.sdr.RadioState

private val BANDS = listOf(433.92e6, 868.3e6, 315e6, 915e6)

/** The list as a table: the time, what it is, how it was received and every value. */
private fun csv(list: List<Packet>): String {
    fun cell(t: String) = "\"" + t.replace("\"", "\"\"") + "\""
    return "time,name,radio,values\n" + list.joinToString("") { p ->
        listOf(Instant.ofEpochMilli(p.time).toString(), p.title, p.info, p.details.joinToString("; ") { "${it.first}=${it.second}" }).joinToString(",", postfix = "\n", transform = ::cell)
    }
}

@Composable
fun ColumnScope.IsmScreen(radio: RadioState) {
    val s by Feeds.ism.collectAsStateWithLifecycle()
    var all by rememberSaveable { mutableStateOf(false) }
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val share = stringResource(R.string.rewind_share)
    val at = History.past.collectAsStateWithLifecycle().value.at
    Panes(0.35f, {
        Dial(radio)
        ChipRow { for (f in BANDS) SmallChip((f / 1e6).toBigDecimal().stripTrailingZeros().toPlainString(), abs(radio.vfo - f) < 1) { Radio.tune(f) } }
    }, {
        PastBar(s.packets.takeIf { it.isNotEmpty() }?.let { it.last().time to System.currentTimeMillis() }, s.packets.take(300).map { it.time })
        val packets = if (at == null) s.packets else s.packets.filter { it.time <= at }
        val devices = if (at == null) s.devices else packets.filter { it.device.isNotEmpty() }.distinctBy { it.device }
        val controls: @Composable () -> Unit = {
            Column {
            // Three different things: which view (segments), what gets in (chip) and an action (button).
            SingleChoiceSegmentedButtonRow(Modifier.fillMaxWidth().padding(horizontal = 12.dp).testTag("views")) {
                SegmentedButton(!all, { all = false }, SegmentedButtonDefaults.itemShape(0, 2), icon = {}) { Text(stringResource(R.string.devices) + " ${devices.size}", fontSize = 13.sp, maxLines = 1) }
                SegmentedButton(all, { all = true }, SegmentedButtonDefaults.itemShape(1, 2), icon = {}) { Text(stringResource(R.string.messages), fontSize = 13.sp, maxLines = 1) }
            }
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                ChipRow(Modifier.weight(1f)) { SmallChip(stringResource(R.string.unknown_too), s.analyze, Modifier.testTag("unknown")) { Feeds.setAnalyze(!s.analyze) } }
                OutlinedButton({
                    val list = if (all) packets else devices
                    scope.launch { Share.send(context, "sensors.csv", "text/csv") { f -> f.writeText(csv(list)) } }
                }, Modifier.padding(end = 8.dp).height(34.dp).testTag("share"), packets.isNotEmpty(), contentPadding = PaddingValues(horizontal = 12.dp)) {
                    Text("⤴", fontSize = 14.sp, modifier = Modifier.semantics { contentDescription = share })
                }
                OutlinedButton(Feeds::clearIsm, Modifier.padding(end = 12.dp).height(34.dp).testTag("clear"), s.packets.isNotEmpty(), contentPadding = PaddingValues(horizontal = 12.dp)) {
                    Text("🗑 " + stringResource(R.string.clear), fontSize = 12.sp, maxLines = 1)
                }
            }
            }
        }
        val wide = wide()
        if (!wide) controls()
        PacketList(if (all) packets else devices, Modifier.weight(1f), stringResource(R.string.ism_empty), controls.takeIf { wide })
    }) { Spectrum(radio) }
}
