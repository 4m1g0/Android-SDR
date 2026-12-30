package org.lizardapps.sdr.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.FlowRowScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.FilterChip
import androidx.compose.material3.LocalMinimumInteractiveComponentSize
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.lizardapps.sdr.R

/*
 * The pieces every application shares, so that all of them look the same: rows of chips with room between them, small headings, and values that
 * say what they are.
 */

/** A group of chips: 8 dp between them and between the lines. [title]: a small heading over them. */
@Composable
fun ChipRow(modifier: Modifier = Modifier, title: String? = null, content: @Composable FlowRowScope.() -> Unit) = Column(modifier.padding(horizontal = 12.dp, vertical = 4.dp)) {
    if (title != null) Text(title, Modifier.padding(bottom = 4.dp), fontSize = 12.sp, color = Dim)
    CompositionLocalProvider(LocalMinimumInteractiveComponentSize provides 32.dp) {       // otherwise each chip carries its own invisible margin
        FlowRow(Modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp), Arrangement.spacedBy(8.dp), itemVerticalAlignment = Alignment.CenterVertically, content = content)
    }
}

/** The chip of all the screens. Only for what is chosen or filtered; an action is a button. */
@Composable
fun SmallChip(text: String, selected: Boolean = false, modifier: Modifier = Modifier, enabled: Boolean = true, onClick: () -> Unit) =
    FilterChip(selected, onClick, { Text(text, fontSize = 13.sp, maxLines = 1) }, modifier.height(34.dp), enabled)

/** The edge of a panel. */
val Edge = Color(0xFF223047)

/** A panel: what goes together, with an edge around it. */
fun Modifier.panel() = clip(RoundedCornerShape(10.dp)).background(Colors.surface).border(1.dp, Edge, RoundedCornerShape(10.dp))

/** One choice of a few, all in sight, in one line. The chosen one is filled. */
@Composable
fun <T> Segments(options: List<Pair<T, String>>, chosen: T?, modifier: Modifier = Modifier, choose: (T) -> Unit) = Row(modifier.fillMaxWidth().height(38.dp).panel()) {
    for ((v, name) in options) Box(Modifier.weight(1f).fillMaxHeight().background(if (v == chosen) Accent else Color.Transparent).clickable { choose(v) }.padding(horizontal = 4.dp), Alignment.Center) {
        Text(name, fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis, fontWeight = if (v == chosen) FontWeight.Bold else null, color = if (v == chosen) Colors.onPrimary else Color.LightGray)
    }
}

/** The pages of a panel, at its top edge: names that take the room they need, and a line under the chosen one. [count]: a number after the name. */
@Composable
fun <T> Tabs(pages: List<Pair<T, String>>, chosen: T, modifier: Modifier = Modifier, count: @Composable (T) -> Int? = { null }, choose: (T) -> Unit) = Column(modifier.fillMaxWidth()) {
    Row(Modifier.fillMaxWidth().height(36.dp)) {
        for ((v, name) in pages) Column(Modifier.weight(name.length + 4f).fillMaxHeight().clickable { choose(v) }, horizontalAlignment = Alignment.CenterHorizontally) {
            Row(Modifier.weight(1f), Arrangement.spacedBy(4.dp), Alignment.CenterVertically) {
                Text(name, Modifier.weight(1f, false), fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis, fontWeight = if (v == chosen) FontWeight.Bold else null, color = if (v == chosen) Accent else Dim)
                count(v)?.let { Text("$it", fontSize = 11.sp, maxLines = 1, color = if (v == chosen) Color.White else Dim) }
            }
            Box(Modifier.fillMaxWidth().height(2.dp).background(if (v == chosen) Accent else Color.Transparent))
        }
    }
    Box(Modifier.fillMaxWidth().height(1.dp).background(Edge))
}

/** A value with its name over it and its unit after it. [help]: what it means, in one or two sentences; a tap shows it. */
class Value(val label: String, val value: String, val unit: String = "", val help: String? = null)

/** Values side by side, as many as fit. The one that is tapped explains itself. */
@Composable
fun Values(values: List<Value>, modifier: Modifier = Modifier) {
    var asked by remember { mutableStateOf<Value?>(null) }
    FlowRow(modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp), Arrangement.spacedBy(8.dp)) {
        for (f in values) Column(Modifier.widthIn(min = 74.dp, max = 220.dp).clip(RoundedCornerShape(8.dp)).background(Plot).clickable(f.help != null) { asked = f }.padding(8.dp, 5.dp)) {
            Text(if (f.help != null) f.label + " ⓘ" else f.label, fontSize = 11.sp, color = Dim, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(if (f.unit.isEmpty()) f.value else f.value + " " + f.unit, fontSize = 15.sp, fontWeight = FontWeight.Medium, color = Color.White)
        }
    }
    asked?.let { f -> HelpDialog(f.label, f.help.orEmpty()) { asked = null } }
}

@Composable
fun HelpDialog(title: String, text: String, close: () -> Unit) =
    AlertDialog(close, confirmButton = { TextButton(close) { Text(stringResource(R.string.accept)) } }, title = { Text(title) }, text = { Text(text) })
