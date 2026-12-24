package org.androidsdr.app.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilterChip
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.ui.unit.em
import androidx.compose.material3.ProvideTextStyle
import androidx.compose.material3.LocalTextStyle
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.androidsdr.app.Antennas
import org.androidsdr.app.Native
import org.androidsdr.app.NativeText
import org.androidsdr.app.R
import org.androidsdr.app.RadioState
import org.androidsdr.app.number
import org.json.JSONObject

val GoodColor = Color(0xFF3DDC97)
val Warn = Color(0xFFFFB84D)
val BadColor = Color(0xFFFF8080)

/** A text of the native code, in the language of the phone. */
@Composable
fun native(text: String) = NativeText.of(LocalContext.current.resources, text)

/** The lines of a text as close as its size asks: the default is a fixed height, made for larger letters. */
@Composable
fun ColumnScope.AntennaScreen(radio: RadioState) = ProvideTextStyle(LocalTextStyle.current.copy(lineHeight = 1.3.em)) { Tabs(radio) }

@Composable
private fun ColumnScope.Tabs(radio: RadioState) {
    var tab by rememberSaveable { mutableStateOf(0) }
    val s by Antennas.state.collectAsStateWithLifecycle()
    val info by produceState<JSONObject?>(null) { value = withContext(Dispatchers.Default) { JSONObject(String(Native.antennaInfo())) } }
    if (tab == 1 && s.test != null) return TestView(radio, s)
    FlowRow(Modifier.padding(horizontal = 12.dp), Arrangement.spacedBy(6.dp)) {
        listOf(R.string.designer, R.string.field_test, R.string.ant_station, R.string.ant_mine).forEachIndexed { i, t -> FilterChip(tab == i, { tab = i }, { Text(stringResource(t), fontSize = 13.sp) }) }
    }
    val modifier = Modifier.weight(1f)
    val i = info ?: return
    when (tab) {
        0 -> Designer(i, s, modifier)
        1 -> TestList(s, modifier)
        2 -> Station(i, s, modifier)
        else -> MyAntennas(i, s, modifier) { tab = 0 }
    }
}

// ---- pieces that the four parts share

/** Lying down side by side, each with its own scroll; upright, the form before the result. */
@Composable
fun FormAndResult(modifier: Modifier, form: @Composable ColumnScope.() -> Unit, result: @Composable ColumnScope.() -> Unit) {
    if (wide()) Row(modifier) {
        Column(Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(horizontal = 12.dp), Arrangement.spacedBy(10.dp), content = result)
        Column(Modifier.width(SIDE).verticalScroll(rememberScrollState()).padding(horizontal = 12.dp), content = form)
    } else Column(modifier.verticalScroll(rememberScrollState()).padding(horizontal = 12.dp)) {
        Column(content = form)
        Column(Modifier.padding(top = 10.dp), Arrangement.spacedBy(10.dp), content = result)
    }
}

@Composable
fun Card(title: String?, modifier: Modifier = Modifier, note: String? = null, content: @Composable ColumnScope.() -> Unit) =
    Column(modifier.fillMaxWidth().background(Colors.surface, RoundedCornerShape(12.dp)).border(1.dp, Grid, RoundedCornerShape(12.dp)).padding(12.dp)) {
        if (title != null) Text(title, Modifier.padding(bottom = if (note == null) 8.dp else 0.dp), fontSize = 15.sp, fontWeight = FontWeight.Bold)
        if (note != null) Text(note, Modifier.padding(bottom = 8.dp), fontSize = 12.sp, color = Dim)
        content()
    }

/** Two cards in a row if there is room for both. */
@Composable
fun Two(first: @Composable (Modifier) -> Unit, second: @Composable (Modifier) -> Unit) {
    if (wide()) Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) { first(Modifier.weight(1f)); second(Modifier.weight(1f)) }
    else { first(Modifier); second(Modifier) }
}

@Composable
fun Note(text: String, color: Color = Warn) = Text(text, Modifier.fillMaxWidth().background(color.copy(alpha = 0.10f), RoundedCornerShape(8.dp)).border(1.dp, color.copy(alpha = 0.35f), RoundedCornerShape(8.dp))
    .padding(10.dp, 8.dp), color = color, fontSize = 13.sp, lineHeight = 18.sp)

@Composable
fun Small(text: String, modifier: Modifier = Modifier) = Text(text, modifier, fontSize = 12.sp, lineHeight = 16.sp, color = Dim)

/** A figure with its name above and a comment below. */
class Fact(val name: String, val value: String, val more: String = "", val color: Color = Color.White)

@Composable
fun Facts(list: List<Fact>, across: Int = if (wide()) 3 else 2) {
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        for (row in list.chunked(across)) Row(Modifier.height(IntrinsicSize.Min), Arrangement.spacedBy(8.dp)) {
            for (f in row) Column(Modifier.weight(1f).fillMaxHeight().background(Colors.surface, RoundedCornerShape(10.dp)).border(1.dp, Grid, RoundedCornerShape(10.dp)).padding(10.dp, 7.dp)) {
                Text(f.name, fontSize = 11.sp, color = Dim)
                Text(f.value, fontSize = if (f.value.length > 14) 14.sp else 17.sp, fontWeight = FontWeight.Bold, color = f.color)
                if (f.more.isNotEmpty()) Text(f.more, fontSize = 11.sp, lineHeight = 14.sp, color = Dim)
            }
            repeat(across - row.size) { Box(Modifier.weight(1f)) }
        }
    }
}

@Composable
fun Action(text: String, modifier: Modifier = Modifier, enabled: Boolean = true, color: Color = Accent, click: () -> Unit) =
    OutlinedButton(click, modifier.heightIn(min = 36.dp), enabled, contentPadding = PaddingValues(12.dp, 4.dp), border = BorderStroke(1.dp, color.copy(alpha = if (enabled) 0.6f else 0.2f))) {
        Text(text, fontSize = 13.sp, color = if (enabled) color else Dim)
    }

/** [options]: identifier and name. */
@Composable
fun Choice(label: String, value: String, options: List<Pair<String, String>>, help: String = "", enabled: Boolean = true, pick: (String) -> Unit) {
    var open by remember { mutableStateOf(false) }
    Row(Modifier.fillMaxWidth().padding(vertical = 3.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        FieldName(label, help, Modifier.weight(1f))
        Box {
            Action((options.find { it.first == value }?.second ?: value) + " ▾", Modifier.widthIn(max = 200.dp), enabled) { open = true }
            DropdownMenu(open, { open = false }) {
                for ((id, title) in options) DropdownMenuItem({ Text(title, color = if (id == value) Accent else Color.White) }, { open = false; pick(id) })
            }
        }
    }
}

@Composable
private fun FieldName(label: String, help: String, modifier: Modifier) = Column(modifier) {
    Text(label, fontSize = 13.sp)
    if (help.isNotEmpty()) Text(help, fontSize = 11.sp, lineHeight = 13.sp, color = Dim)
}

/** A number with its unit. [hint]: what is used if it is empty. Out of [low]..[high] it turns red and says the limits. */
@Composable
fun NumberRow(label: String, value: String, unit: String, hint: String = "", help: String = "", low: Double? = null, high: Double? = null, enabled: Boolean = true, set: (String) -> Unit) {
    val v = number(value)
    val wrong = value.isNotBlank() && (v == null || low != null && v < low || high != null && v > high)
    val limits = if (low != null && high != null) stringResource(R.string.ant_limits, bound(low), bound(high), unit).trim() else ""
    Row(Modifier.fillMaxWidth().padding(vertical = 3.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        FieldName(label, listOf(help, limits).filter { it.isNotEmpty() }.joinToString("\n"), Modifier.weight(1f))
        Field(value, set, Modifier.width(128.dp), hint, unit, wrong, KeyboardType.Decimal, enabled)
    }
}

/** 0.05, 40 000, 6e9: short, without zeros. */
private fun bound(v: Double) = v.toBigDecimal().stripTrailingZeros().toPlainString()

@Composable
fun Field(value: String, set: (String) -> Unit, modifier: Modifier = Modifier, hint: String = "", unit: String = "", wrong: Boolean = false, keyboard: KeyboardType = KeyboardType.Text,
    enabled: Boolean = true, lines: Int = 1) {
    // The text being typed: what is stored may be a cleaned copy of it.
    var typed by remember { mutableStateOf(value) }
    if (typed != value && (keyboard != KeyboardType.Decimal || number(typed) != number(value))) typed = value
    BasicTextField(typed, { typed = it; set(it) }, modifier, enabled, textStyle = TextStyle(Color.White.copy(alpha = if (enabled) 1f else 0.5f), 15.sp), keyboardOptions = KeyboardOptions(keyboardType = keyboard),
        singleLine = lines == 1, minLines = lines, cursorBrush = SolidColor(Accent)) { inner ->
        Row(Modifier.background(Plot, RoundedCornerShape(8.dp)).border(1.dp, if (wrong) BadColor else Grid, RoundedCornerShape(8.dp)).heightIn(min = 38.dp).padding(9.dp, 6.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.weight(1f)) {
                if (typed.isEmpty()) Text(hint, fontSize = 15.sp, color = Axis, maxLines = 1)
                inner()
            }
            if (unit.isNotEmpty()) Text(unit, Modifier.padding(start = 4.dp), fontSize = 12.sp, color = Dim, maxLines = 1)
        }
    }
}

/** The first cell of a row stays while the others scroll sideways. */
class Cells(val cells: List<String>, val strong: Boolean = false)

@Composable
fun Table(head: List<String>, rows: List<Cells>, first: Dp, column: Dp, height: Dp = 28.dp) {
    @Composable fun cell(text: String, w: Dp, strong: Boolean, header: Boolean) = Box(Modifier.height(if (header) 34.dp else height).width(w),
        if (w == first) Alignment.CenterStart else Alignment.CenterEnd) {
        Text(text, fontSize = if (header) 11.sp else 13.sp, lineHeight = if (header) 13.sp else 15.sp, color = if (header) Dim else if (strong) Accent else Color.White,
            textAlign = if (w == first) TextAlign.Start else TextAlign.End, maxLines = 2, overflow = TextOverflow.Ellipsis)
    }
    Row {
        Column(Modifier.width(first)) {
            cell(head[0], first, false, true)
            for (r in rows) cell(r.cells[0], first, r.strong, false)
        }
        Column(Modifier.weight(1f).horizontalScroll(rememberScrollState())) {
            Row { for (h in head.drop(1)) cell(h, column, false, true) }
            for (r in rows) Row { for (c in r.cells.drop(1)) cell(c, column, r.strong, false) }
        }
    }
}

fun copyText(c: Context, text: String) = c.getSystemService(ClipboardManager::class.java).setPrimaryClip(ClipData.newPlainText("Android SDR", text))

fun shareText(c: Context, title: String, text: String) =
    c.startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_SUBJECT, title).putExtra(Intent.EXTRA_TEXT, text), null))

@Composable
fun Named(name: String, value: String) = Row(Modifier.fillMaxWidth().padding(vertical = 3.dp), Arrangement.SpaceBetween) {
    Text(name, Modifier.weight(1f), fontSize = 13.sp)
    Text(value, fontSize = 13.sp, fontWeight = FontWeight.Bold)
}
