package org.androidsdr.app.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.androidsdr.app.Packet
import org.androidsdr.app.R
import java.text.DateFormat
import java.util.Date

/** Newest first; a tap shows everything a packet has. */
@Composable
fun PacketList(packets: List<Packet>, modifier: Modifier) {
    var open by remember { mutableStateOf<Long?>(null) }
    val time = remember { DateFormat.getTimeInstance(DateFormat.MEDIUM) }
    LazyColumn(modifier.fillMaxWidth()) {
        if (packets.isEmpty()) item { Text(stringResource(R.string.no_packets), Modifier.padding(16.dp), color = Color.Gray) }
        items(packets, key = { it.id }) { p ->
            Column(Modifier.fillMaxWidth().clickable { open = if (open == p.id) null else p.id }.padding(12.dp, 5.dp)) {
                Text(p.title, fontSize = 14.sp, color = if (p.good) Color.White else Color(0xFFFF8A70), maxLines = if (open == p.id) 20 else 2)
                Text(time.format(Date(p.time)) + "  " + p.info, fontSize = 12.sp, color = Color.LightGray)
                if (open == p.id) SelectionContainer {
                    Column(Modifier.padding(top = 4.dp)) {
                        for ((k, v) in p.details) Row {
                            Text(k, Modifier.weight(0.4f), fontSize = 12.sp, color = Accent)
                            Text(v, Modifier.weight(0.6f), fontSize = 12.sp)
                        }
                    }
                }
            }
        }
    }
}
