package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.offset
import android.graphics.Bitmap
import android.graphics.Canvas
import androidx.activity.compose.BackHandler
import androidx.annotation.StringRes
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.graphics.createBitmap
import java.util.Locale
import kotlin.math.abs
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.lizardapps.sdr.Lora
import org.lizardapps.sdr.LoraPacket
import org.lizardapps.sdr.R
import org.lizardapps.sdr.double
import org.lizardapps.sdr.objects
import org.lizardapps.sdr.text
import org.json.JSONArray
import org.json.JSONObject

private fun JSONArray.strings() = List(length()) { getString(it) }
val Good = Color(0xFF3DDC97)
val Bad = Color(0xFFFF8A70)

/** Eight code words of 4 + [cr] bits, or as many as the block has. [fixed]: after the correction. */
private class Block(j: JSONObject, val first: Int, val nibble: Int) {
    val header = j.getString("kind") == "header"
    val index = j.getInt("index")
    val cr = j.getInt("cr")
    val reduced = j.getBoolean("reduced_rate")
    val symbols = j.getJSONArray("symbols").ints()
    val gray = j.getJSONArray("gray").ints()
    val words = j.getJSONArray("codewords").strings()
    val fixed = j.getJSONArray("fixed").strings()
    val nibbles = j.getJSONArray("nibbles").ints()
    val status = j.getJSONArray("status").ints()
}

/** The answer to "inspect", or to "decode". */
private class Inspection(val j: JSONObject) {
    val layout = if (j.has("start")) PacketLayout(j) else null
    val margins = j.optJSONArray("margins")?.ints() ?: IntArray(0)
    val stages: JSONObject? = j.optJSONObject("stages")
    val blocks: List<Block> = buildList {
        var first = 0
        var nibble = 0
        for (b in stages?.getJSONArray("blocks")?.objects().orEmpty()) Block(b, first, nibble).also { add(it); first += it.symbols.size; nibble += it.nibbles.size }
    }
    val explicit = stages?.optBoolean("explicit") ?: true
    private fun bytes(key: String) = stages?.optString(key).orEmpty().chunked(2).filter { it.length == 2 }.map { it.toInt(16) }
    val whitened = bytes("whitened")
    val whitening = bytes("whitening")
    val payload = bytes("payload")
    val fields = j.optJSONArray("fields")?.objects().orEmpty()
    fun block(symbol: Int) = blocks.find { symbol >= it.first && symbol < it.first + it.symbols.size }
    fun wrong(symbol: Int) = block(symbol)?.status?.any { it == 2 } == true
    fun weak(symbol: Int) = (margins.getOrNull(symbol) ?: 255) < 60
}

@StringRes
fun loraError(code: String?) = when (code) {
    "no_iq" -> R.string.lora_err_iq
    "no_packet" -> R.string.lora_err_packet
    "no_sf" -> R.string.lora_err_sf
    "nothing_found" -> R.string.lora_err_nothing
    "no_file" -> R.string.lora_err_file
    else -> R.string.lora_err_settings
}

private suspend fun chirps(args: String) = withContext(Dispatchers.Default) { Lora.query("chirps", args).let { if (it.error == null) Chirps(it) to null else null to it.error } }

/** The chirps of the packet [id], or with null the ones of the channel now, with what can be done with them. */
@Composable
fun ChirpPane(id: Long?, selected: Int?, onSelect: (Int?) -> Unit) {
    var res by rememberSaveable { mutableIntStateOf(1) }
    var dechirp by rememberSaveable { mutableStateOf(false) }
    var ideal by rememberSaveable { mutableStateOf(false) }
    var values by rememberSaveable { mutableStateOf(true) }
    var bands by rememberSaveable { mutableStateOf(true) }
    var menu by remember { mutableStateOf(false) }
    var help by remember { mutableStateOf(false) }
    var view by remember { mutableStateOf<ChirpView?>(null) }
    var range by remember { mutableStateOf(0 to 0) }
    val context = LocalContext.current
    val settings = "id=${id ?: "live"};res=$res;dechirp=${if (dechirp) 1 else 0}"
    val full by produceState<Pair<Chirps?, String?>>(null to null, settings) {
        while (true) {
            value = chirps("$settings;cols=1600").let { if (it.first == null && it.second == null) value else it }
            if (id != null) break
            delay(1500)
        }
    }
    val image = full.first
    val sharp by produceState<Chirps?>(null, image, range) {        // only the visible part, with the same colours
        val i = image ?: return@produceState
        val (from, to) = range
        if (id == null || i.dechirp != dechirp || to - from > i.samples * 0.7 || i.hop <= maxOf(1, i.win / 8) && i.rows >= 256) { value = null; return@produceState }
        delay(250)
        value = chirps("$settings;cols=1600;from=$from;to=$to;lo=${i.lo};hi=${i.hi}").first
    }
    Box(Modifier.fillMaxSize().clipToBounds()) {
        AndroidView({ c -> ChirpView(c).also { v -> v.onRange = { x, y -> range = x to y }; view = v } }, Modifier.fillMaxSize()) {
            it.onSelect = onSelect
            it.image = image
            it.detail = sharp?.takeIf { s -> s.samples == image?.samples }
            it.bands = bands
            it.values = values
            it.ideal = ideal
            it.selected = selected
        }
        if (image == null && full.second != null) Text(stringResource(loraError(full.second)), Modifier.align(Alignment.Center).padding(24.dp), color = Color.LightGray, fontSize = 13.sp)
        Row(Modifier.align(Alignment.TopEnd).padding(top = 18.dp)) {
            Overlay("⤢") { view?.reset() }
            Overlay("?") { help = true }
            Box {
                Overlay("☰") { menu = true }
                DropdownMenu(menu, { menu = false }) {
                    @Composable fun Check(@StringRes name: Int, on: Boolean, set: () -> Unit) = DropdownMenuItem({ Text((if (on) "✓  " else "     ") + stringResource(name)) }, set)
                    Check(R.string.lora_dechirp, dechirp) { dechirp = !dechirp }
                    if (id != null) {
                        Check(R.string.lora_ideal, ideal) { ideal = !ideal }
                        Check(R.string.lora_values, values) { values = !values }
                        Check(R.string.lora_bands, bands) { bands = !bands }
                    }
                    listOf(R.string.lora_res_low, R.string.lora_res_med, R.string.lora_res_high).forEachIndexed { i, name -> Check(name, res == i) { res = i } }
                    DropdownMenuItem({ Text("     " + stringResource(R.string.lora_share_png)) }, {
                        menu = false
                        view?.let { v ->
                            val b = createBitmap(v.width, v.height).also { v.draw(Canvas(it)) }
                            Lora.share(context, "lora-chirps-${id ?: "live"}${if (dechirp) "-dechirp" else ""}.png", "image/png") { f -> f.outputStream().use { b.compress(Bitmap.CompressFormat.PNG, 100, it) } }
                        }
                    })
                }
            }
        }
    }
    if (help) Help(R.string.lora_help_title, R.string.lora_help_chirps) { help = false }
}

@Composable
fun Overlay(text: String, onClick: () -> Unit) =
    Text(text, Modifier.padding(3.dp).background(Colors.surface.copy(alpha = 0.75f), RoundedCornerShape(8.dp)).clickable(onClick = onClick).padding(12.dp, 6.dp), fontSize = 16.sp, color = Accent)

@Composable
fun Help(@StringRes title: Int, @StringRes text: Int, close: () -> Unit) = AlertDialog(close, confirmButton = { TextButton(close) { Text(stringResource(R.string.close)) } },
    title = { Text(stringResource(title)) }, text = { Text(stringResource(text), Modifier.verticalScroll(rememberScrollState()), fontSize = 14.sp) })

/** [hopping]: true, only of LR-FHSS; false, only of LoRa. */
private enum class Page(@param:StringRes val title: Int, val hopping: Boolean? = null) {
    CONTENT(R.string.lora_content), RADIO(R.string.lora_radio), SYMBOL(R.string.lora_symbol, false), HOP(R.string.fhss_hop, true), STAGES(R.string.lora_stages, false), TRY(R.string.lora_try, false)
}

/** A packet: what it says, and how it came through the air: chirps and symbols of LoRa, or hops and bits of LR-FHSS. [all]: the ones of the list, to go from one to the next. */
@Composable
fun ColumnScope.LoraPacketScreen(p: LoraPacket, all: List<LoraPacket>, go: (Long) -> Unit, close: () -> Unit) {
    var page by rememberSaveable { mutableStateOf(Page.CONTENT) }          // the same one from packet to packet
    val detail = if (p.hopping) Page.HOP else Page.SYMBOL
    val fits = page.hopping == null || page.hopping == p.hopping
    key(p.id) { OnePacket(p, all, if (fits) page else detail, detail, { page = it }, go, close) }
}

/** [piece]: the symbol or hop chosen. */
@Composable
private fun ColumnScope.OnePacket(p: LoraPacket, all: List<LoraPacket>, page: Page, detail: Page, setPage: (Page) -> Unit, go: (Long) -> Unit, close: () -> Unit) {
    BackHandler(onBack = close)
    val context = LocalContext.current
    var piece by rememberSaveable { mutableStateOf(if (p.hopping) maxOf(0, p.hops.indexOfFirst { !it.header && it.ok }) else null) }
    var ignore by rememberSaveable { mutableStateOf(false) }
    var share by remember { mutableStateOf(false) }
    val answer by produceState<Lora.Answer?>(null, p, ignore) { value = Lora.ask("inspect", "id=${p.id};ignore_crc=${if (ignore) 1 else 0}") }
    val ins = remember(answer) { answer?.takeIf { it.error == null }?.let { Inspection(it.json) } }
    val shareIt = stringResource(R.string.lora_share)
    Panes(0.45f, {
        val i = all.indexOfFirst { it.id == p.id }
        Row(Modifier.padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically) {
            TextButton(close, Modifier.width(48.dp), contentPadding = PaddingValues(0.dp)) { Text("‹", fontSize = 26.sp) }
            Column(Modifier.weight(1f)) {
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
                    ModulationTag(p)
                    Text(networkName(p).takeIf { it != "—" } ?: "LoRa", fontSize = 14.sp, fontWeight = FontWeight.Bold, maxLines = 1)
                    Text("CRC " + crcMark(p), fontSize = 12.sp, color = crcColor(p), maxLines = 1)
                }
                Text(String.format(Locale.US, "%s · %.4f MHz · %.0f dB · %d B", clockText(p.time), p.freq / 1e6, p.snr, p.length), fontSize = 11.sp, color = Dim, maxLines = 1)
            }
            TextButton({ go(all[i + 1].id) }, Modifier.width(38.dp), enabled = i >= 0 && i + 1 < all.size, contentPadding = PaddingValues(0.dp)) { Text("◀") }      // the older one
            TextButton({ go(all[i - 1].id) }, Modifier.width(38.dp), enabled = i > 0, contentPadding = PaddingValues(0.dp)) { Text("▶") }
            Box {
                TextButton({ share = true }, Modifier.width(40.dp).semantics { contentDescription = shareIt }, contentPadding = PaddingValues(0.dp)) { Text("⋮", fontSize = 22.sp) }
                DropdownMenu(share, { share = false }) {
                    DropdownMenuItem({ Text("JSON") }, { share = false; Lora.shareJson(context, listOf(p)) })
                    DropdownMenuItem({ Text(stringResource(R.string.lora_share_hex)) }, { share = false; Lora.share(context, "packet-${p.id}.hex", "text/plain") { it.writeText(p.payload + "\n") } })
                    DropdownMenuItem({ Text(stringResource(R.string.lora_share_iq)) }, { share = false; Lora.shareIq(context, p) }, enabled = ins?.j?.optBoolean("iq") == true)
                }
            }
        }
    }, {
        Column(Modifier.weight(1f).padding(8.dp, 4.dp).panel()) {
        Tabs(Page.entries.filter { it.hopping == null || it.hopping == p.hopping }.map { it to stringResource(it.title) }, page, choose = setPage)
        if (ins == null) Text(answer?.let { stringResource(loraError(it.error)) } ?: "…", Modifier.padding(16.dp), color = Color.Gray)
        else key(page) {
            Column(Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(12.dp, 4.dp)) {
                when (page) {
                    Page.SYMBOL -> SymbolPage(p, ins, piece) { piece = it }
                    Page.HOP -> HopPage(p, piece ?: 0) { piece = it }
                    Page.RADIO -> if (p.hopping) HopRadioPage(p, piece) { piece = it; setPage(Page.HOP) } else RadioPage(p, ins) { i -> piece = ins.layout!!.pieces.indexOfFirst { it.index == i }; setPage(Page.SYMBOL) }
                    Page.CONTENT -> ContentPage(p, ins, ignore) { ignore = it }
                    Page.STAGES -> StagesPage(ins)
                    Page.TRY -> TryPage(p, ignore)
                }
            }
        }
        }
    }) {
        val choose = { i: Int? -> piece = i; if (i != null) setPage(detail) }
        Box(Modifier.padding(horizontal = 8.dp).panel()) { if (p.hopping) HopPane(p, piece, choose) else ChirpPane(p.id, piece, choose) }
    }
}

// ------------------------------------------------------------------ one symbol, step by step

@Composable
private fun Title(text: String) = Text(text, Modifier.padding(top = 10.dp, bottom = 2.dp), fontWeight = FontWeight.Bold, fontSize = 14.sp, color = Accent)

@Composable
private fun Note(text: String) = Text(text, fontSize = 12.sp, color = Color.LightGray)

@Composable
private fun Mono(text: AnnotatedString) = Text(text, Modifier.padding(vertical = 2.dp), fontSize = 13.sp, fontFamily = FontFamily.Monospace)
@Composable
private fun Mono(text: String) = Mono(AnnotatedString(text))

private fun bits(v: Int, n: Int) = v.toString(2).padStart(n, '0')
private fun hex(v: Int, digits: Int = 2) = v.toString(16).uppercase(Locale.US).padStart(digits, '0')

@Composable
private fun SymbolPage(p: LoraPacket, ins: Inspection, piece: Int?, choose: (Int) -> Unit) {
    val pieces = ins.layout!!.pieces
    val k = piece?.takeIf { it in pieces.indices }
    val list = rememberLazyListState()
    LaunchedEffect(k) { if (k != null && list.layoutInfo.visibleItemsInfo.none { it.index == k }) list.animateScrollToItem(maxOf(0, k - 3)) }
    Row(verticalAlignment = Alignment.CenterVertically) {
        TextButton({ choose(maxOf(0, (k ?: 1) - 1)) }) { Text("◀") }
        LazyRow(Modifier.weight(1f), list) {
            itemsIndexed(pieces) { i, x ->
                val bad = x.index != null && (ins.wrong(x.index) || ins.weak(x.index))
                Text("${x.value ?: "▼"}", Modifier.padding(1.dp).background(if (i == k) Color(x.part.color).copy(alpha = 0.45f) else Colors.surface, RoundedCornerShape(4.dp)).clickable { choose(i) }.padding(6.dp, 5.dp),
                    fontSize = 12.sp, fontFamily = FontFamily.Monospace, color = if (bad) Bad else Color(x.part.color))
            }
        }
        TextButton({ choose(minOf(pieces.size - 1, (k ?: -1) + 1)) }) { Text("▶") }
    }
    if (k == null) return Note(stringResource(R.string.lora_choose_symbol))
    val x = pieces[k]
    Text(stringResource(x.part.title), color = Color(x.part.color), fontWeight = FontWeight.Bold)
    Note(stringResource(x.part.help))
    val i = x.index
    if (i == null) {
        if (x.part == Part.SYNC && p.sync != null) {
            Mono("0x${hex(p.sync)} → ${p.sync shr 4} · 8 = ${(p.sync shr 4) * 8},  ${p.sync and 15} · 8 = ${(p.sync and 15) * 8}")
            Note(syncName(p.sync))
        }
        return
    }
    val sf = ins.layout.sf
    val spectrum by produceState<Lora.Answer?>(null, i) { value = Lora.ask("symbol", "id=${p.id};index=$i").takeIf { it.error == null } }
    Title("1 · " + stringResource(R.string.lora_step_fft))
    Note(stringResource(R.string.lora_step_fft_help, 1 shl sf))
    spectrum?.let { s ->
        Spectrum(s.data, s.json.getInt("peak"), s.json.getInt("second"))
        Note(stringResource(R.string.lora_step_fft_result, s.json.getInt("peak"), s.json.getDouble("peak_db"), s.json.getInt("second"), s.json.getDouble("second_db")))
        if (ins.weak(i)) Text(stringResource(R.string.lora_weak, ins.margins[i]), fontSize = 12.sp, color = Bad)
    } ?: if (!ins.j.getBoolean("iq")) Note(stringResource(R.string.lora_err_iq)) else Unit

    val b = ins.block(i) ?: return Note(stringResource(R.string.lora_no_block))
    val at = i - b.first
    val rows = if (b.reduced) sf - 2 else sf
    val v = (x.value!! - 1) and ((1 shl sf) - 1)
    val w = if (b.reduced) v shr 2 else v
    Title("2 · " + stringResource(R.string.lora_step_gray))
    Note(stringResource(if (b.reduced) R.string.lora_step_gray_reduced else R.string.lora_step_gray_help))
    Mono("${x.value} − 1 = $v" + if (b.reduced) "\n$v ÷ 4 = $w" else "")
    Mono("${bits(w, rows)}  = $w\n${bits(w shr 1, rows)}  = $w ≫ 1\n${bits(b.gray[at], rows)}  XOR = ${b.gray[at]}")

    Title("3 · " + stringResource(R.string.lora_step_interleaver))
    Note(stringResource(R.string.lora_step_interleaver_help, b.symbols.size, rows, 4 + b.cr))
    var word by remember(i) { mutableIntStateOf(0) }
    Interleaver(b, rows, at, word) { word = it }

    Title("4 · " + stringResource(R.string.lora_step_hamming))
    Note(stringResource(when (b.cr) { 1 -> R.string.lora_step_hamming_1; 2 -> R.string.lora_step_hamming_2; else -> R.string.lora_step_hamming_3 }, 4 + b.cr))
    for (r in b.words.indices) Mono(buildAnnotatedString {
        if (r == word) withStyle(SpanStyle(background = Accent.copy(alpha = 0.3f))) { append("%2d ".format(r)) } else append("%2d ".format(r))
        b.words[r].forEachIndexed { c, bit ->
            val changed = b.status[r] == 1 && bit != b.fixed[r][c]
            withStyle(SpanStyle(if (changed || b.status[r] == 2) Bad else if (c == at) Color(x.part.color) else Color.White, fontWeight = if (c == at) FontWeight.Bold else null)) { append(bit) }
            if (c == 3) append(' ')
        }
        append(" → ")
        if (b.status[r] == 1) append("${b.fixed[r].take(4)} → ")
        append(b.nibbles[r].toString(16).uppercase(Locale.US))
        append(when (b.status[r]) { 1 -> "  ✓*"; 2 -> "  ✗"; else -> "" })
    })
    Note(stringResource(R.string.lora_step_hamming_key))

    Title("5 · " + stringResource(R.string.lora_step_bytes))
    Bytes(ins, b)
}

/** The header, and the bytes that this block gives. */
@Composable
private fun Bytes(ins: Inspection, b: Block) {
    val stages = ins.stages!!
    val head = if (ins.explicit) 5 else 0
    if (b.header && ins.explicit) {
        val n = b.nibbles
        Note(stringResource(R.string.lora_step_header))
        Mono(n.take(5).joinToString(" ") { it.toString(16).uppercase(Locale.US) })
        Mono("${stringResource(R.string.lora_length)} = ${n[0] * 16 + n[1]}\nCR = 4/${4 + (n[2] shr 1)}\nCRC = ${if (n[2] and 1 == 1) "1" else "0"}")
        val rx = (n[3] and 1) * 16 + n[4]
        val calc = stages.double("check_calc")?.toInt() ?: 0
        Text(stringResource(R.string.lora_header_check, "0x${hex(rx)}", "0x${hex(calc)}"), fontSize = 12.sp, color = if (rx == calc) Good else Bad)
    }
    if (!stages.optBoolean("header_ok")) return Note(stringResource(R.string.lora_header_bad))
    Note(stringResource(R.string.lora_step_white))
    val first = maxOf(0, b.nibble - head) / 2
    val last = (b.nibble + b.nibbles.size - head - 1).floorDiv(2)
    val all = ins.blocks.flatMap { it.nibbles.asList() }
    for (n in first..last) {
        val lo = all.getOrNull(head + 2 * n) ?: break
        val hi = all.getOrNull(head + 2 * n + 1) ?: break
        val byte = hi * 16 + lo
        val nibbles = "%X %X → %02X".format(lo, hi, byte)
        when {
            n < ins.payload.size -> Mono("#%-3d %s ⊕ %02X = %02X %s".format(n, nibbles, ins.whitening[n], ins.payload[n], ins.payload[n].let { if (it in 33..126) "'${it.toChar()}'" else "" }))
            n < ins.payload.size + 2 && stages.optBoolean("crc_present") -> Mono("CRC  $nibbles")
            else -> Mono("—    $nibbles")
        }
    }
    if (stages.optBoolean("crc_present")) Crc(stages)
}

@Composable
private fun Crc(stages: JSONObject) {
    val rx = stages.double("crc_rx")?.toInt()
    val calc = stages.double("crc_calc")?.toInt()
    if (rx != null && calc != null) Text(stringResource(R.string.lora_crc_check, "0x${hex(rx, 4)}", "0x${hex(calc, 4)}"), fontSize = 12.sp, color = if (rx == calc) Good else Bad)
}

/** Power of every bin: 0..255 for -20..60 dB over the noise. */
@Composable
private fun Spectrum(data: ByteArray, peak: Int, second: Int) {
    val m = rememberTextMeasurer(16)
    Canvas(Modifier.fillMaxWidth().padding(vertical = 4.dp).height(110.dp).background(Plot, RoundedCornerShape(6.dp))) {
        val top = 16.dp.toPx()
        val floor = size.height - 14.dp.toPx()
        val n = data.size
        fun y(v: Int) = floor - v / 255f * (floor - top)
        fun x(k: Int) = (k + 0.5f) / n * size.width
        val across = size.width.toInt()
        drawPath(Path().apply {                                 // the strongest bin of each pixel
            for (c in 0 until across) {
                val from = c * n / across
                val v = (from until maxOf(from + 1, (c + 1) * n / across)).maxOf { data[it].toInt() and 255 }
                if (c == 0) moveTo(0f, y(v)) else lineTo(c.toFloat(), y(v))
            }
        }, Accent, style = Stroke(1.dp.toPx()))
        for ((k, color) in listOf(second to Bad, peak to Good)) {
            drawCircle(color, 3.dp.toPx(), Offset(x(k), y(data[k].toInt() and 255)))
            label(m, "$k", x(k).coerceIn(14.dp.toPx(), maxOf(14.dp.toPx(), size.width - 14.dp.toPx())), 1.dp.toPx() + if (k == second && abs(x(k) - x(peak)) < 30.dp.toPx()) 13.dp.toPx() else 0f, 0.5f, 0f, color)
        }
        label(m, "0", 2.dp.toPx(), size.height, 0f, 1f)
        label(m, "${n - 1}", size.width - 2.dp.toPx(), size.height, 1f, 1f)
    }
}

/** At the left the symbols as they arrive, one in each column; at the right the code words, one in each row. The same colour is the same code word. */
@Composable
private fun Interleaver(b: Block, rows: Int, symbol: Int, word: Int, choose: (Int) -> Unit) {
    val m = rememberTextMeasurer(64)
    val columns = b.symbols.size
    fun owner(column: Int, bit: Int) = Math.floorMod(column - bit - 1, rows)
    Canvas(Modifier.fillMaxWidth().padding(vertical = 4.dp).height((rows * 17 + 16).dp).pointerInput(b) {
        detectTapGestures { p ->
            val cell = (size.width - 16.dp.toPx()) / (2 * columns)
            val r = ((p.y - 16.dp.toPx()) / 17.dp.toPx()).toInt()
            if (r !in 0 until rows) return@detectTapGestures
            choose(if (p.x < cell * columns) owner((p.x / cell).toInt(), r) else r)
        }
    }) {
        val cell = (size.width - 16.dp.toPx()) / (2 * columns)
        val high = 17.dp.toPx()
        val top = 16.dp.toPx()
        val second = cell * columns + 16.dp.toPx()
        fun cell(x: Float, y: Float, bit: Char, k: Int, strong: Boolean) {
            val hue = Color.hsv(k * 360f / rows, 0.65f, 0.95f)
            drawRect(hue.copy(alpha = if (k == word) 0.85f else 0.28f), Offset(x + 1, y + 1), Size(cell - 2, high - 2))
            if (strong) drawRect(Color.White, Offset(x + 1, y + 1), Size(cell - 2, high - 2), style = Stroke(1.dp.toPx()))
            label(m, "$bit", x + cell / 2, y + high / 2, 0.5f, 0.5f, if (k == word) Color.Black else Color.White)
        }
        for (c in 0 until columns) {
            label(m, "${b.first + c}", c * cell + cell / 2, 0f, 0.5f, 0f, if (c == symbol) Color.White else Dim, 10.sp)
            val g = bits(b.gray[c], rows)
            for (r in 0 until rows) {
                cell(c * cell, top + r * high, g[r], owner(c, r), c == symbol)
                cell(second + c * cell, top + r * high, b.words[r][c], r, c == symbol)
            }
        }
        label(m, "→", cell * columns + 8.dp.toPx(), top + rows * high / 2, 0.5f, 0.5f)
    }
}

// ------------------------------------------------------------------ the whole packet

@Composable
fun Field(name: String, value: String, color: Color = Color.White) {
    if (value.isEmpty()) return
    Row(Modifier.fillMaxWidth().padding(vertical = 1.dp)) {
        Text(name, Modifier.weight(0.38f).padding(end = 6.dp), fontSize = 12.sp, color = Dim)
        Text(value, Modifier.weight(0.62f), fontSize = 12.sp, color = color)
    }
}
@Composable
private fun Field(@StringRes name: Int, value: String, color: Color = Color.White) = Field(stringResource(name), value, color)
@Composable
fun yes(v: Boolean) = stringResource(if (v) R.string.lora_yes else R.string.lora_no)

@Composable
fun syncName(sync: Int) = when (sync) { 0x34 -> stringResource(R.string.lora_sync_public); 0x12 -> stringResource(R.string.lora_sync_private); 0x2B -> "Meshtastic"; else -> stringResource(R.string.lora_sync_other) }

@Composable
private fun RadioPage(p: LoraPacket, ins: Inspection, go: (Int) -> Unit) {
    val j = ins.j
    val s = ins.stages
    fun n(key: String, d: Int = 1) = fixed(j.optDouble(key, 0.0), d)
    Field(R.string.lora_frequency, "%.4f MHz · %d kHz · SF%d".format(Locale.US, p.freq / 1e6, p.bw / 1000, p.sf))
    Field("SNR / RSSI", "${n("snr_db")} dB / ${n("rssi_db")} dBFS")
    Field(R.string.lora_cfo, "${n("cfo_hz", 0)} Hz (${n("cfo_ppm", 2)} ppm)")
    Field(R.string.lora_sto, "${n("sto_bins", 2)} · ${n("sto_us")} µs")
    Field(R.string.lora_sfo, "${n("sfo_ppm")} ppm")
    Field(R.string.lora_direction, stringResource(if (p.inverted) R.string.lora_down else R.string.lora_up))
    Field(R.string.lora_preamble, "${ins.layout!!.pieces.count { it.part == Part.PREAMBLE }}")
    Field(R.string.lora_sync, p.sync?.let { "0x${hex(it)} · ${syncName(it)}" } ?: "?")
    if (s != null) {
        val header = s.optBoolean("header_ok")
        Field(R.string.lora_header, if (!ins.explicit) stringResource(R.string.lora_implicit) else if (header) "✓" else stringResource(R.string.lora_header_bad), if (header) Good else Bad)
        if (header) {
            Field(R.string.lora_length, "${s.optInt("length")} B · CR 4/${4 + s.optInt("cr")} · CRC ${yes(s.optBoolean("crc_present"))} · LDRO ${yes(s.optBoolean("ldro"))}")
            Crc(s)
        }
        Field(R.string.lora_corrections, "${s.optInt("corrected")} ✓ · ${s.optInt("uncorrectable")} ✗", if (s.optInt("uncorrectable") > 0) Bad else Color.White)
        Field(R.string.lora_symbols, "${s.optInt("n_symbols")}" + if (header) " / ${s.optInt("expected")}" else "")
        if (s.optBoolean("truncated")) Text(stringResource(R.string.lora_truncated), fontSize = 12.sp, color = Bad)
    }
    Field(R.string.lora_airtime, "${n("airtime_ms")} ms")
    val doubtful = ins.layout.symbols.indices.filter { ins.weak(it) || ins.wrong(it) }
    if (doubtful.isNotEmpty()) {
        Title(stringResource(R.string.lora_doubtful))
        for (i in doubtful.take(80)) Text("#$i = ${ins.layout.symbols[i]}: " + listOfNotNull(
            if (ins.weak(i)) stringResource(R.string.lora_weak, ins.margins[i]) else null, if (ins.wrong(i)) stringResource(R.string.lora_wrong_block) else null).joinToString("; "),
            Modifier.clickable { go(i) }.padding(vertical = 3.dp), fontSize = 12.sp, color = Bad)
    }
    Title(stringResource(R.string.lora_spectra))
    Note(stringResource(R.string.lora_spectra_help))
    SymbolMap(p.id, go)
}

/** The spectra of all the symbols: one in each column, with the values upwards. */
@Composable
private fun SymbolMap(id: Long, go: (Int) -> Unit) {
    val map by produceState<Pair<Bitmap, Int>?>(null, id) {
        val a = Lora.ask("symbols", "id=$id")
        if (a.error == null) value = withContext(Dispatchers.Default) {
            val n = a.json.getInt("rows")
            val bins = a.json.getInt("cols")
            if (n == 0) null else Bitmap.createBitmap(IntArray(n * bins) { CHIRP_COLORS[a.data[it % n * bins + bins - 1 - it / n].toInt() and 255] }, n, bins, Bitmap.Config.ARGB_8888) to n
        }
    }
    val (bitmap, n) = map ?: return
    AndroidView({ c -> object : android.view.View(c) {
        override fun onDraw(canvas: Canvas) = canvas.drawBitmap(bitmap, null, android.graphics.Rect(0, 0, width, height), null)
    } }, Modifier.fillMaxWidth().height(180.dp).padding(vertical = 4.dp).pointerInput(n) { detectTapGestures { go((it.x / size.width * n).toInt().coerceIn(0, n - 1)) } })
}

private val KINDS = mapOf("mac" to Color(0xFF4CC2FF), "addr" to Color(0xFFFFB84D), "ctr" to Color(0xFFB48CFF), "mic" to Color(0xFFFF8A70), "enc" to Color(0xFF94A1B5), "pl" to Color(0xFF3DDC97))

@Composable
private fun ContentPage(p: LoraPacket, ins: Inspection, ignore: Boolean, setIgnore: (Boolean) -> Unit) {
    if (p.crcOk == false) SmallChip(stringResource(R.string.lora_ignore_crc), ignore) { setIgnore(!ignore) }
    if (ins.payload.isEmpty()) return Note(stringResource(R.string.lora_no_payload))
    ins.j.text("text")?.let { Text("“$it”", Modifier.padding(vertical = 4.dp), fontSize = 16.sp) }
    SelectionContainer { Column { Layers(ins.j) } }
    Title(stringResource(R.string.lora_bytes))
    var field by remember { mutableStateOf<JSONObject?>(null) }
    val owner = IntArray(ins.payload.size) { i -> ins.fields.indexOfFirst { i >= it.getInt("start") && i < it.getInt("end") } }
    SelectionContainer {
        FlowRow {
            ins.payload.forEachIndexed { i, v ->
                val f = ins.fields.getOrNull(owner[i])
                Text(hex(v), Modifier.background(if (f != null && f === field) KINDS.getValue(f.getString("cls")).copy(alpha = 0.4f) else Color.Transparent).clickable { field = f }.padding(3.dp, 2.dp),
                    fontSize = 13.sp, fontFamily = FontFamily.Monospace, color = f?.let { KINDS[it.getString("cls")] } ?: Color.White)
            }
        }
    }
    FlowRow(horizontalArrangement = Arrangement.spacedBy(12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        for (f in ins.fields) Text("■ " + f.getString("name"), Modifier.clickable { field = if (field === f) null else f }.padding(vertical = 2.dp), fontSize = 11.sp, color = KINDS.getValue(f.getString("cls")),
            fontWeight = if (field === f) FontWeight.Bold else null)
    }
}

/** What LoRaWAN or Meshtastic say in the packet. */
@Composable
fun Layers(j: JSONObject) {
    j.optJSONObject("wan")?.let { WanLayer(it) }
    j.optJSONObject("mesh")?.let { MeshLayer(it) }
}

@Composable
fun micText(status: String) = stringResource(when (status) { "ok" -> R.string.lora_mic_ok; "bad" -> R.string.lora_mic_bad; else -> R.string.lora_mic_unknown })
fun micColor(status: String) = when (status) { "ok" -> Good; "bad" -> Bad; else -> Color.LightGray }

private fun plain(v: Any?): String = when (v) {
    is JSONObject -> v.keys().asSequence().joinToString(", ") { "${it.replace('_', ' ')} ${plain(v.opt(it))}" }
    is JSONArray -> List(v.length()) { plain(v.opt(it)) }.joinToString(", ")
    null, JSONObject.NULL -> "—"
    else -> v.toString()
}

@Composable
private fun WanLayer(l: JSONObject) {
    Title("LoRaWAN")
    Field(R.string.lora_type, l.optString("mtype"))
    Field(R.string.lora_direction, stringResource(if (l.optBoolean("uplink")) R.string.lora_up else R.string.lora_down))
    val mic = l.optString("mic_status")
    Field("MIC", listOfNotNull(micText(mic), l.text("mic"), l.text("mic_key_label"), if (mic == "bad") l.text("mic_expected")?.let { "≠ $it" } else null).joinToString(" · "), micColor(mic))
    val a = l.optJSONObject("devaddr_info")
    l.text("devaddr")?.let { Field("DevAddr", it) }
    if (a != null) Field("NetID", "${a.text("net_id") ?: "—"} · type ${a.text("type") ?: "?"} · NwkID ${a.text("nwk_id") ?: "?"}" + l.text("net_name")?.let { " · $it" }.orEmpty())
    l.optJSONObject("fctrl")?.let { f -> Field("FCtrl", f.keys().asSequence().filter { f.opt(it) == true }.joinToString(" · ") { it.uppercase(Locale.US) }.ifEmpty { "—" } + " · FOptsLen ${f.optInt("fopts_len")}") }
    if (l.has("fcnt16")) {
        val t = l.optJSONObject("fcnt_track")
        val notes = listOfNotNull(if (t?.optBoolean("duplicate") == true) stringResource(R.string.lora_repeated) else null, if (t?.optBoolean("reset") == true) stringResource(R.string.lora_restarted) else null,
            t?.optInt("gap")?.takeIf { it > 0 }?.let { stringResource(R.string.lora_lost, it) })
        Field("FCnt", (listOf("${l.optInt("fcnt16")} → ${l.optLong("fcnt32")}") + notes).joinToString(" · "), if (notes.isEmpty()) Color.White else Color(0xFFFFB84D))
        Field("FPort", "${l.text("fport") ?: "—"} · " + stringResource(if (l.optBoolean("confirmed")) R.string.lora_confirmed else R.string.lora_unconfirmed))
    }
    l.text("lorawan_version")?.let { Field(R.string.lora_version, it) }
    l.text("join_eui")?.let { Field("JoinEUI", it) }
    l.text("dev_eui")?.let { Field("DevEUI", it) }
    l.text("dev_nonce")?.let { Field("DevNonce", it) }
    l.optJSONObject("join_accept")?.let { x ->
        Title("JoinAccept")
        for (k in x.keys()) Field(k.replace('_', ' '), plain(x.opt(k)))
        Field(R.string.lora_session, stringResource(if (l.optBoolean("session_keys_derived")) R.string.lora_session_yes else R.string.lora_session_no))
    }
    for ((key, name) in listOf("fopts_commands" to "MAC (FOpts)", "mac_commands" to "MAC (FPort 0)")) l.optJSONArray(key)?.objects()?.let { list ->
        Title(name)
        for (c in list) Field("0x${hex(c.optInt("cid"))} ${c.optString("name")}", c.optJSONObject("fields")?.takeIf { it.length() > 0 }?.let(::plain) ?: c.text("raw") ?: "—")
    }
    l.text("frm_payload_hex")?.let {
        Title("FRMPayload")
        Field(R.string.lora_encrypted, it)
        val open = l.text("frm_payload_plain_hex")
        Field(R.string.lora_decrypted, open?.let { h -> "$h\n“${l.optString("frm_payload_ascii")}”" } ?: stringResource(if (mic == "bad") R.string.lora_need_right else R.string.lora_need_key), if (open != null) Good else Color.Gray)
    }
    l.optJSONObject("plan")?.let { x ->
        val c = x.optJSONObject("channel")
        Field(R.string.lora_plan, listOfNotNull(x.text("name"), c?.let { it.optString("kind") + it.text("index")?.let { i -> " #$i" }.orEmpty() + it.text("sub_band")?.let { b -> " ($b)" }.orEmpty() }, x.text("data_rate")?.let { "DR$it" }).joinToString(" · "))
    }
}

@Composable
private fun MeshLayer(m: JSONObject) {
    val h = m.getJSONObject("header")
    Title("Meshtastic")
    Field(R.string.lora_from_to, "${h.optString("sender_str")} → ${h.optString("dest_str")}")
    Field("Packet ID", "0x${h.optLong("packet_id").toString(16)}")
    Field(R.string.lora_hops, "${h.text("hops_away") ?: "?"} · hop limit ${h.optInt("hop_limit")} · hop start ${h.optInt("hop_start")}")
    Field("Flags", "want ACK ${yes(h.optBoolean("want_ack"))} · MQTT ${yes(h.optBoolean("via_mqtt"))}")
    Field("Channel hash", "0x${hex(h.optInt("channel_hash"))}")
    Field("Next hop / relay", "0x${hex(h.optInt("next_hop"))} / 0x${hex(h.optInt("relay_node"))}")
    val open = m.optBoolean("decrypted")
    Field(R.string.lora_decrypted, if (open) stringResource(R.string.lora_with_channel, m.optString("channel")) else stringResource(R.string.lora_mesh_closed), if (open) Good else Color.Gray)
    val d = m.optJSONObject("data") ?: return
    Title(d.optString("portnum_name"))
    for (k in d.keys()) if (k !in listOf("portnum", "portnum_name", "decoded", "payload")) Field(k.replace('_', ' '), if (k in listOf("dest", "source")) "!%08x".format(d.optLong(k)) else plain(d.opt(k)))
    val x = d.optJSONObject("decoded") ?: return
    for (k in x.keys()) if (k !in listOf("latitude_i", "longitude_i", "fields", "_unknown", "snr_towards", "snr_back", "hw_model", "role")) {
        val v = x.opt(k)
        if (v is JSONObject) { Text(k.replace('_', ' '), fontSize = 12.sp, color = Accent); for (n in v.keys()) Field(n.replace('_', ' '), plain(v.opt(n))) } else Field(k.replace('_', ' '), plain(v))
    }
    for (k in listOf("fields", "_unknown")) x.optJSONArray(k)?.objects()?.forEach { RawField(it, "") }
}

@Composable
private fun RawField(f: JSONObject, path: String) {
    val at = path + f.optString("field")
    Field("field $at (${f.optString("wire")})", f.text("text")?.let { "“$it”" } ?: f.text("value") ?: f.text("hex").orEmpty())
    f.optJSONArray("fields")?.objects()?.forEach { RawField(it, "$at.") }
}

@Composable
private fun StagesPage(ins: Inspection) {
    if (ins.blocks.isEmpty()) return Note(stringResource(R.string.lora_no_block))
    Note(stringResource(R.string.lora_stages_help))
    SelectionContainer {
        Column {
            for (b in ins.blocks) {
                Title("${b.index} · " + stringResource(if (b.header) R.string.lora_header else R.string.lora_payload) + " · CR 4/${4 + b.cr}" + if (b.reduced) " · SF−2" else "")
                Mono(stringResource(R.string.lora_symbols) + ": " + b.symbols.joinToString(" "))
                Mono("Gray: " + b.gray.joinToString(" "))
                Mono(buildAnnotatedString { b.words.forEachIndexed { i, w -> withStyle(SpanStyle(when (b.status[i]) { 0 -> Color.White; 1 -> Color(0xFFFFB84D); else -> Bad })) { append("$w ") } } })
                Mono("→ " + b.nibbles.indices.joinToString(" ") { b.nibbles[it].toString(16).uppercase(Locale.US) + when (b.status[it]) { 1 -> "*"; 2 -> "!"; else -> "" } })
            }
            fun line(v: List<Int>) = v.joinToString(" ") { hex(it) }
            Title(stringResource(R.string.lora_whitening))
            Mono(line(ins.whitened) + "\n⊕\n" + line(ins.whitening) + "\n=\n" + line(ins.payload))
            ins.stages?.let { Crc(it) }
        }
    }
}

// ------------------------------------------------------------------ other settings

@Composable
fun NumberField(name: String, value: Int, set: (Int) -> Unit, modifier: Modifier = Modifier.width(92.dp)) {
    var text by remember(value) { mutableStateOf("$value") }
    OutlinedTextField(text, { t -> text = t.filter { it.isDigit() }.take(4); text.toIntOrNull()?.let(set) }, modifier, label = { Text(name, fontSize = 11.sp, maxLines = 1) }, singleLine = true,
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number))
}

@Composable
private fun TryPage(p: LoraPacket, ignore: Boolean) {
    val scope = rememberCoroutineScope()
    var sf by rememberSaveable { mutableIntStateOf(p.sf) }
    var inverted by rememberSaveable { mutableStateOf(p.inverted) }
    var explicit by rememberSaveable { mutableStateOf(true) }
    var ldro by rememberSaveable { mutableStateOf("auto") }
    var length by rememberSaveable { mutableIntStateOf(p.length.takeIf { it > 0 } ?: 20) }
    var cr by rememberSaveable { mutableIntStateOf(1) }
    var crc by rememberSaveable { mutableStateOf(true) }
    var busy by remember { mutableStateOf(false) }
    var decoded by remember { mutableStateOf<Lora.Answer?>(null) }
    var found by remember { mutableStateOf<Lora.Answer?>(null) }
    fun work(block: suspend () -> Unit) { busy = true; scope.launch { try { block() } finally { busy = false } } }

    Title(stringResource(R.string.lora_auto_try))
    Note(stringResource(R.string.lora_auto_try_help))
    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Button({ work { found = Lora.ask("try", "id=${p.id}") } }, enabled = !busy) { Text(stringResource(R.string.lora_try_coding), fontSize = 12.sp) }
        Button({ work { found = Lora.ask("try", "id=${p.id};iq=1") } }, enabled = !busy) { Text(stringResource(R.string.lora_try_all), fontSize = 12.sp) }
    }
    if (busy) Note("…")
    found?.let { a ->
        if (a.error != null) return@let Text(stringResource(loraError(a.error)), color = Bad, fontSize = 12.sp)
        val list = a.json.getJSONArray("results").objects()
        val right = list.count { it.optBoolean("crc_ok") }
        Text(if (right > 0) stringResource(R.string.lora_try_right, right) else stringResource(R.string.lora_try_none), fontSize = 12.sp, color = if (right > 0) Good else Bad)
        for (r in list) {
            val i = r.optJSONObject("implicit")
            Column(Modifier.fillMaxWidth().clickable {
                sf = r.getInt("sf"); inverted = r.getBoolean("inverted"); ldro = if (r.getBoolean("ldro")) "1" else "0"; explicit = i == null
                if (i != null) { length = i.getInt("length"); cr = i.getInt("cr"); crc = i.getBoolean("crc") }
            }.padding(vertical = 3.dp)) {
                Text((if (r.isNull("crc_ok")) "–" else if (r.optBoolean("crc_ok")) "✓" else "✗") + "  SF${r.getInt("sf")} · " + stringResource(if (r.getBoolean("inverted")) R.string.lora_down else R.string.lora_up) + " · " +
                    (i?.let { stringResource(R.string.lora_implicit) + " ${it.getInt("length")} B, 4/${4 + it.getInt("cr")}, CRC ${yes(it.getBoolean("crc"))}" } ?: stringResource(R.string.lora_explicit)) +
                    " · LDRO ${yes(r.getBoolean("ldro"))}", fontSize = 12.sp, color = if (r.optBoolean("crc_ok")) Good else Color.White)
                r.text("payload")?.let { Text(it, fontSize = 11.sp, fontFamily = FontFamily.Monospace, color = Color.Gray, maxLines = 1) }
            }
        }
    }

    Title(stringResource(R.string.lora_by_hand))
    val flush = Modifier.offset(x = (-12).dp)
    ChipRow(flush, title = stringResource(R.string.lora_spreading)) { for (v in 7..12) SmallChip("SF$v", sf == v) { sf = v } }
    ChipRow(flush, title = stringResource(R.string.lora_packet_is)) {
        SmallChip(stringResource(R.string.lora_down), inverted) { inverted = !inverted }
        SmallChip(stringResource(R.string.lora_implicit), !explicit) { explicit = !explicit }
    }
    ChipRow(flush, title = stringResource(R.string.lora_ldro)) { for ((v, name) in listOf("auto" to stringResource(R.string.auto), "1" to yes(true), "0" to yes(false))) SmallChip(name, ldro == v) { ldro = v } }
    if (!explicit) {
        NumberField(stringResource(R.string.lora_length), length, { length = it })
        ChipRow(flush, title = stringResource(R.string.lora_coding)) {
            for (v in 1..4) SmallChip("4/${4 + v}", cr == v) { cr = v }
            SmallChip("CRC", crc) { crc = !crc }
        }
    }
    Button({ work {
        decoded = Lora.ask("decode", "id=${p.id};sf=$sf;inverted=${if (inverted) 1 else 0};explicit=${if (explicit) 1 else 0};length=$length;cr=$cr;crc=${if (crc) 1 else 0};ldro=$ldro;ignore_crc=${if (ignore) 1 else 0}")
    } }, enabled = !busy) { Text(stringResource(R.string.lora_decode), fontSize = 12.sp) }
    decoded?.let { a ->
        if (a.error != null) return@let Text(stringResource(loraError(a.error)), color = Bad, fontSize = 12.sp)
        val j = a.json
        val ok = j.optBoolean("header_ok")
        Text(if (!ok) stringResource(R.string.lora_header_bad) else "${j.optInt("length")} B · CR 4/${4 + j.optInt("cr")} · CRC " + if (j.isNull("crc_ok")) "–" else if (j.optBoolean("crc_ok")) "✓" else "✗",
            fontSize = 13.sp, color = if (ok && (j.isNull("crc_ok") || j.optBoolean("crc_ok"))) Good else Bad)
        if (ok) SelectionContainer { Column { Mono(j.optString("payload")); j.text("text")?.let { Text("“$it”") }; Layers(j) } }
    }
}
