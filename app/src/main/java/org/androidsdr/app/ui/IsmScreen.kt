package org.androidsdr.app.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlin.math.abs
import org.androidsdr.app.Feeds
import org.androidsdr.app.History
import org.androidsdr.app.R
import org.androidsdr.app.Radio
import org.androidsdr.app.RadioState

private val BANDS = listOf(433.92e6, 868.3e6, 315e6, 915e6)

@Composable
fun ColumnScope.IsmScreen(radio: RadioState) {
    val s by Feeds.ism.collectAsStateWithLifecycle()
    var all by rememberSaveable { mutableStateOf(false) }
    val at = History.past.collectAsStateWithLifecycle().value.at
    Panes(0.35f, {
        Dial(radio)
        FlowRow(Modifier.padding(horizontal = 12.dp), Arrangement.spacedBy(6.dp)) {
            for (f in BANDS) FilterChip(abs(radio.vfo - f) < 1, { Radio.tune(f) }, { Text((f / 1e6).toBigDecimal().stripTrailingZeros().toPlainString(), fontSize = 13.sp) })
        }
    }, {
        PastBar(s.packets.takeIf { it.isNotEmpty() }?.let { it.last().time to System.currentTimeMillis() }, s.packets.take(300).map { it.time })
        val packets = if (at == null) s.packets else s.packets.filter { it.time <= at }
        val devices = if (at == null) s.devices else packets.filter { it.device.isNotEmpty() }.distinctBy { it.device }
        FlowRow(Modifier.fillMaxWidth().padding(start = 12.dp), Arrangement.spacedBy(6.dp)) {
            FilterChip(!all, { all = false }, { Text(stringResource(R.string.devices) + " ${devices.size}", fontSize = 13.sp) })
            FilterChip(all, { all = true }, { Text(stringResource(R.string.messages), fontSize = 13.sp) })
            FilterChip(s.analyze, { Feeds.setAnalyze(!s.analyze) }, { Text(stringResource(R.string.unknown_too), fontSize = 13.sp) })
            TextButton(Feeds::clearIsm) { Text(stringResource(R.string.clear), fontSize = 12.sp) }
        }
        PacketList(if (all) packets else devices, Modifier.weight(1f))
    }) { Spectrum(radio) }
}
