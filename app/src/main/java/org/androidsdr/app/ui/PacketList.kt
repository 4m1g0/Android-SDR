package org.androidsdr.app.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.text.DateFormat
import java.util.Date
import org.androidsdr.app.Packet
import org.androidsdr.app.R

/** Newest first; a tap shows everything a packet has. [empty]: what to say while there is nothing. [header]: scrolls with the list, where the height is short. */
@Composable
fun PacketList(packets: List<Packet>, modifier: Modifier, empty: String? = null, header: (@Composable () -> Unit)? = null) {
    var open by remember { mutableStateOf<Long?>(null) }
    val time = remember { DateFormat.getTimeInstance(DateFormat.MEDIUM) }
    val list = rememberLazyListState()
    LaunchedEffect(header != null) { list.scrollToItem(0) }          // the header arrives when the phone turns: it must not stay over the edge
    LazyColumn(modifier.fillMaxWidth(), list) {
        if (header != null) item("header") { header() }
        if (packets.isEmpty()) item { Text(empty ?: stringResource(R.string.no_packets), Modifier.padding(16.dp), color = Color.Gray) }
        items(packets, key = { it.id }) { p ->
            Column(Modifier.fillMaxWidth().clickable { open = if (open == p.id) null else p.id }.padding(12.dp, 5.dp)) {
                Row {
                    Text(p.title, Modifier.weight(1f), fontSize = 14.sp, color = if (p.good) Color.White else Color(0xFFFF8A70), maxLines = if (open == p.id) 20 else 2)
                    Text(if (open == p.id) "▾" else "▸", Modifier.padding(start = 8.dp), color = Accent)
                }
                Text(time.format(Date(p.time)) + "  " + p.info, fontSize = 12.sp, color = Color.LightGray)
                if (open == p.id) SelectionContainer {
                    Column(Modifier.padding(top = 4.dp)) {
                        for ((k, v) in p.details) Row(Modifier.padding(vertical = 1.dp), Arrangement.spacedBy(8.dp)) {
                            val (name, value) = readable(k, v)
                            Text(name, Modifier.weight(0.4f), fontSize = 13.sp, color = Accent)
                            Text(value, Modifier.weight(0.6f), fontSize = 13.sp)
                        }
                    }
                }
            }
        }
    }
}

private val UNITS = listOf("_km_h" to "km/h", "_m_s" to "m/s", "_mi_h" to "mph", "_kPa" to "kPa", "_hPa" to "hPa", "_PSI" to "PSI", "_C" to "°C", "_F" to "°F", "_mm" to "mm", "_V" to "V", "_dB" to "dB", "_lux" to "lx")

/** The decoders name their fields like `temperature_C`: the name in words and the unit beside the value. */
private fun readable(key: String, value: String): Pair<String, String> {
    val unit = UNITS.firstOrNull { key.endsWith(it.first) }
    val name = key.removeSuffix(unit?.first.orEmpty()).replace('_', ' ').replaceFirstChar(Char::uppercase)
    return name to if (unit == null) value else "$value ${unit.second}"
}
