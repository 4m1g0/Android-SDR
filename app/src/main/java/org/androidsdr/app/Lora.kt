package org.androidsdr.app

import android.annotation.SuppressLint
import android.content.ClipData
import android.content.Context
import android.content.Intent
import android.util.Log
import androidx.core.content.FileProvider
import androidx.core.content.edit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class LoraPlan(val id: String, val name: String, val channels: List<Double>, val center: Double, val rate: Int)
/** [dr]: data rate, SF, kHz. */
class LoraRegion(val id: String, val name: String, val dr: List<List<Int>>, val up: List<Double>, val more: List<Double>, val rx2: Double, val rx2Dr: Int,
    val up125: Double, val up500: Double, val down500: Double)
class MeshPreset(val name: String, val sf: Int, val bw: Int, val cr: Int)
class MeshSlot(val freq: Double, val slot: Int, val slots: Int, val sf: Int, val bw: Int, val cr: Int)
data class MeshChoice(val region: String = "EU_868", val preset: String = "LongFast", val name: String = "", val slot: Int = 0)

/** A frame of LoRa, or of LR-FHSS ([hopping]): what both have in common, and what only one has is null or empty in the other. */
class LoraPacket(val json: JSONObject) {
    val hopping = json.optString("modulation") == "lrfhss"
    val id = json.getLong("id")
    val time = (json.getDouble("t") * 1000).toLong()
    val freq = json.getDouble("freq_hz")
    val sf = json.getInt("sf")
    val bw = json.getInt("bw")
    val snr = json.getDouble("snr_db")
    val air = json.optDouble("airtime_ms", 0.0)
    val length = json.optInt("length")
    val headerOk = json.optBoolean("header_ok")
    val crcOk: Boolean? = if (json.isNull("crc_ok")) null else json.optBoolean("crc_ok")
    val good = headerOk && crcOk != false
    val sync: Int? = if (json.isNull("sync")) null else json.optInt("sync")
    val inverted = json.optBoolean("iq_inverted")
    val payload: String = json.optString("payload")
    val text = json.text("text")
    val network: String = json.optString("network")
    val summary: String = json.optString("summary")
    val wan: JSONObject? = json.optJSONObject("wan")
    val mesh: JSONObject? = json.optJSONObject("mesh")
    val device get() = wan?.text("devaddr") ?: wan?.text("dev_eui")
    val header get() = mesh?.optJSONObject("header")
    val decoded get() = mesh?.optJSONObject("data")?.optJSONObject("decoded")
    /** SF, or the data rate of LR-FHSS. */
    val rate = if (hopping) json.text("data_rate")?.substringAfter(' ') ?: "CR ${json.optString("cr")}" else "SF$sf"
    /** Header copies and fragments, each at another frequency. */
    val hops by lazy { json.optJSONArray("hops")?.objects()?.map(::FhssHop).orEmpty() }
    override fun toString() = "$rate $summary"
}

/** [t] and [ms]: from the beginning of the frame. [errors]: wrong bits that were corrected; null: it could not be known. */
class FhssHop(j: JSONObject) {
    val header = j.getBoolean("header")
    val index = j.getInt("index")
    val freq = j.getDouble("freq_hz")
    val t = j.getDouble("t_ms")
    val ms = j.getDouble("ms")
    val bits = j.getInt("bits")
    val ok = j.getBoolean("ok")
    val outside = j.getBoolean("outside")
    val errors = j.double("errors")?.toInt()
    val snr = j.double("snr_db")
}

/** [sf] 0: all. [sync] "" = any. [direction]: "0" devices, "1" gateways, "both". [implicit]: "" or "length,cr,crc". [focus] -1: the views go to where something is being received.
 *  [fhss]: LR-FHSS is looked for too, anywhere in the capture. */
data class LoraState(
    val plan: String = "", val bw: Int = 125_000, val sf: Int = 0, val sync: String = "", val direction: String = "0", val ldro: String = "auto", val implicit: String = "",
    val mesh: Boolean = false, val choice: MeshChoice = MeshChoice(), val wanKeys: String = "", val meshKeys: String = "", val focus: Int = -1,
    val status: JSONObject? = null, val packets: List<LoraPacket> = emptyList(), val recorded: JSONObject? = null,
    val fhss: Boolean = true,
) {
    val width get() = if (plan.isEmpty()) bw else 125_000
}

/** A device of LoRaWAN: by its address, or by its identifier when it asks to join. */
class WanDevice(val id: String) {
    var up = 0; var down = 0; var lost = 0; var repeated = 0; var restarts = 0
    var counter: Long? = null
    var network: String? = null
    var mic = "unknown"
    var join = false
    var battery: String? = null
    var last: LoraPacket? = null
    val rates = sortedSetOf<String>()
    val ports = sortedSetOf<Int>()
}

class MeshNode(val id: String) {
    var packets = 0; var recent = 0
    var long: String? = null; var short: String? = null; var hardware: String? = null; var role: String? = null
    var hops: Int? = null
    var mqtt = false
    var relay = 0
    var lat: Double? = null; var lon: Double? = null; var altitude: Double? = null
    val metrics = sortedMapOf<String, Double>()
    var port: String? = null
    var snr = 0.0
    var last = 0L
    val trail = ArrayList<Pair<Double, Double>>()
    val name get() = long ?: short ?: id
}

/** The LoRa receiver: what it is told to receive, what it has received, and questions about it to the native code, that keeps the samples. */
@SuppressLint("StaticFieldLeak")               // the application context
object Lora {
    val BANDWIDTHS = listOf(125_000, 250_000, 500_000)
    private const val KEEP = 1000
    private const val FIRST_PLAN = "EU868"            // until another one is chosen: everything is received without setting anything
    private const val RATE = 1_024_000
    private const val WIDE_RATE = 1_920_000
    private lateinit var context: Context
    private val prefs by lazy { context.getSharedPreferences("feeds", Context.MODE_PRIVATE) }
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private val _state = MutableStateFlow(LoraState())
    val state = _state.asStateFlow()
    private var live = false

    class Answer(val json: JSONObject, val data: ByteArray) { val error get() = json.text("error") }

    fun query(what: String, args: String = ""): Answer {
        val b = Native.loraQuery(what, args)
        val cut = b.indexOf('\n'.code.toByte()).let { if (it < 0) b.size else it }
        return Answer(JSONObject(String(b, 0, cut)), if (cut < b.size) b.copyOfRange(cut + 1, b.size) else ByteArray(0))
    }

    /** The same, away from the UI thread. */
    suspend fun ask(what: String, args: String = ""): Answer = withContext(Dispatchers.Default) { query(what, args) }

    private val tables by lazy { query("plans").json }
    private fun JSONArray.numbers() = List(length()) { getDouble(it) }
    val plans by lazy { tables.getJSONArray("plans").objects().map { LoraPlan(it.getString("id"), it.getString("name"), it.getJSONArray("channels").numbers(), it.getDouble("center_hz"), it.getInt("rate")) } }
    val regions by lazy {
        tables.getJSONArray("regions").objects().map { r ->
            val dr = r.getJSONArray("dr")
            LoraRegion(r.getString("id"), r.getString("name"), List(dr.length()) { i -> dr.getJSONArray(i).numbers().map { it.toInt() } }, r.getJSONArray("up").numbers(),
                r.getJSONArray("more").numbers(), r.getDouble("rx2_hz"), r.getInt("rx2_dr"), r.getDouble("up125"), r.getDouble("up500"), r.getDouble("down500"))
        }
    }
    val presets by lazy { tables.getJSONArray("mesh_presets").objects().map { MeshPreset(it.getString("name"), it.getInt("sf"), it.getInt("bw"), it.getInt("cr")) } }
    val meshRegions: List<String> by lazy { tables.getJSONArray("mesh_regions").objects().map { it.getString("id") } }
    fun slot(c: MeshChoice): MeshSlot? = query("slot", "region=${c.region};preset=${c.preset};name=${c.name.replace(";", "")};slot=${c.slot}").takeIf { it.error == null }?.json?.let {
        MeshSlot(it.getDouble("freq_hz"), it.getInt("slot"), it.getInt("slots"), it.getInt("sf"), it.getInt("bw"), it.getInt("cr"))
    }

    fun init(c: Context) {
        context = c
        _state.value = prefs.run {
            LoraState(getString("lora_plan", FIRST_PLAN)!!, getInt("lora_bw", 125_000), getInt("lora_sf", 0), getString("lora_sync", "")!!,
                getString("lora_direction", null) ?: if (getBoolean("lora_inverted", false)) "both" else "0", getString("lora_ldro", "auto")!!, getString("lora_implicit", "")!!,
                getBoolean("lora_mesh", false), MeshChoice(getString("mesh_region", "EU_868")!!, getString("mesh_preset", "LongFast")!!, getString("mesh_name", "")!!, getInt("mesh_slot", 0)),
                getString("lora_keys", "")!!, getString("mesh_keys", "")!!,
                fhss = getBoolean("fhss_auto", true))
        }
    }

    // ---- radio

    private val plan get() = _state.value.plan.let { id -> if (id.isEmpty()) null else plans.find { it.id.equals(id, true) } }
    /** The channels of 500 kHz are where the wide LR-FHSS of US915 is (1.5 MHz): to take it in, a faster capture nearer to its centre. */
    private val wide get() = _state.value.run { fhss && plan.isEmpty() && !mesh && bw == 500_000 }

    /** What the capture needs to take in the whole plan. */
    val rate: Int get() = plan?.rate?.takeIf { it > 0 } ?: if (wide) WIDE_RATE else RATE
    fun center(vfo: Double): Double = plan?.center ?: (vfo + if (wide) 120e3 else 200e3)

    fun settings(): List<Pair<String, String>> = _state.value.run {
        listOf("bw" to "$bw", "sf" to if (sf == 0) "auto" else "$sf", "sync" to sync, "iq_inverted" to direction, "ldro" to ldro, "implicit" to implicit,
            "lorawan_keys" to wanKeys, "mesh_keys" to meshKeys, "focus" to if (focus < 0) "auto" else "$focus", "live" to if (live) "1" else "0",
            "fhss" to if (fhss) "1" else "0", "plan" to plan)
    }

    private val active get() = Radio.state.value.app == AppId.LORA

    fun set(change: (LoraState) -> LoraState) {
        val before = settings()
        val rateBefore = rate
        _state.update(change)
        val s = _state.value
        prefs.edit {
            if (s.plan.isNotEmpty()) putString("lora_plan_last", s.plan)
            putString("lora_plan", s.plan); putInt("lora_bw", s.bw); putInt("lora_sf", s.sf); putString("lora_sync", s.sync); putString("lora_direction", s.direction)
            putString("lora_ldro", s.ldro); putString("lora_implicit", s.implicit); putBoolean("lora_mesh", s.mesh)
            putString("mesh_region", s.choice.region); putString("mesh_preset", s.choice.preset); putString("mesh_name", s.choice.name); putInt("mesh_slot", s.choice.slot)
            putString("lora_keys", s.wanKeys); putString("mesh_keys", s.meshKeys)
            putBoolean("fhss_auto", s.fhss)
        }
        if (!active) return
        if (rate != rateBefore && !Radio.state.value.demo) return Radio.relaunch()
        val now = settings()
        for ((old, new) in before zip now) if (old != new) Native.set(new.first, new.second)
        if (before.last() != now.last() && !Radio.state.value.demo) Radio.recenter()        // a recording stays where it was made
    }

    /** All the channels of the plan that was used last. */
    fun allChannels() = usePlan(prefs.getString("lora_plan_last", FIRST_PLAN)!!)
    fun oneChannel() = set { it.copy(plan = "", mesh = false) }
    fun usePlan(id: String) = set { it.copy(plan = id, mesh = false, sf = 0, sync = "", implicit = "", ldro = "auto", focus = -1) }

    /** False: the receiver cannot take in that bandwidth. */
    fun useMesh(c: MeshChoice): Boolean {
        val s = slot(c) ?: return false
        if (s.bw !in BANDWIDTHS) return false
        set { it.copy(plan = "", mesh = true, choice = c, bw = s.bw, sf = s.sf, sync = "2B", direction = "0", implicit = "", ldro = "auto", focus = -1) }
        Radio.tune(s.freq)
        return true
    }

    /** One channel of a network, at one data rate. */
    fun useChannel(freq: Double, sf: Int, bw: Int, down: Boolean) {
        set { it.copy(plan = "", mesh = false, bw = bw, sf = sf, sync = "34", direction = if (down) "1" else "0", implicit = "", ldro = "auto", focus = -1) }
        Radio.tune(freq)
    }

    /** The views go to a channel of the plan, until something arrives in another one. */
    fun look(channel: Int) { if (active) Native.set("show", "$channel") }

    /** The samples of the live view are only kept while somebody looks at them. */
    fun setLive(on: Boolean) {
        live = on
        if (active) Native.set("live", if (on) "1" else "0")
    }

    // ---- what arrives

    fun message(m: JSONObject) {
        when (m.getString("type")) {
            "state" -> _state.update { it.copy(status = m) }
            "recorded" -> _state.update { it.copy(recorded = m) }
            "packet" -> LoraPacket(m).let { p -> _state.update { it.copy(packets = (listOf(p) + it.packets).take(KEEP)) } }
        }
    }

    fun stopped() = _state.update { it.copy(status = null) }

    fun clear() {
        scope.launch {
            ask("clear")
            _state.update { it.copy(packets = emptyList()) }
        }
    }

    /** Null if they are right; the packets that are kept are read again with them. Otherwise which of the two is wrong. */
    suspend fun setKeys(wan: String, mesh: String): String? {
        var answer: Answer? = null
        for ((what, lines) in listOf("wan_keys" to wan, "mesh_keys" to mesh)) {
            answer = ask(what, lines)
            if (answer.error == null) continue
            if (what == "mesh_keys") ask("wan_keys", _state.value.wanKeys)
            return what
        }
        val again = withContext(Dispatchers.Default) { answer!!.json.getJSONArray("packets").objects().map(::LoraPacket).associateBy { it.id } }
        set { s -> s.copy(wanKeys = wan, meshKeys = mesh, packets = s.packets.map { again[it.id] ?: it }) }
        return null
    }

    /** Records what the receiver takes in; the state gets [LoraState.recorded] when it ends. */
    fun record(seconds: Double) {
        _state.update { it.copy(recorded = null) }
        Native.set("record", String.format(Locale.US, "%.1f,%s", seconds, File(context.cacheDir, "lora.cu8").path))
    }

    // ---- who is there

    fun devices(packets: List<LoraPacket>): List<WanDevice> {
        val all = LinkedHashMap<String, WanDevice>()
        for (p in packets.asReversed()) {
            val w = p.wan ?: continue
            val id = p.device ?: continue
            val d = all.getOrPut(id) { WanDevice(id) }
            if (w.optBoolean("uplink")) d.up++ else d.down++
            d.last = p
            d.rates += p.rate
            if (!w.has("devaddr")) d.join = true
            d.network = w.text("net_name") ?: d.network
            if (w.optString("mic_status") != "unknown") d.mic = w.optString("mic_status")
            w.double("fport")?.let { d.ports += it.toInt() }
            if (w.optBoolean("uplink")) w.optJSONObject("fcnt_track")?.let { c ->
                d.counter = c.optLong("fcnt32")
                d.lost += c.optInt("gap")
                if (c.optBoolean("duplicate")) d.repeated++
                if (c.optBoolean("reset")) d.restarts++
            }
            for (k in listOf("fopts_commands", "mac_commands")) for (m in w.optJSONArray(k)?.objects().orEmpty()) m.optJSONObject("fields")?.text("battery_text")?.let { d.battery = it }
        }
        return all.values.sortedByDescending { it.last?.time ?: 0 }
    }

    fun nodes(packets: List<LoraPacket>, now: Long): List<MeshNode> {
        val all = LinkedHashMap<String, MeshNode>()
        for (p in packets.asReversed()) {
            val h = p.header ?: continue
            val n = h.getString("sender_str").let { all.getOrPut(it) { MeshNode(it) } }
            n.packets++
            if (now - p.time < 600_000) n.recent++
            n.last = p.time
            n.snr = p.snr
            n.hops = h.double("hops_away")?.toInt() ?: n.hops
            n.mqtt = h.optBoolean("via_mqtt")
            n.relay = h.optInt("relay_node")
            val d = p.decoded ?: continue
            n.port = p.mesh?.optJSONObject("data")?.text("portnum_name")
            n.long = d.text("long_name") ?: n.long
            n.short = d.text("short_name") ?: n.short
            n.hardware = d.text("hw_model_name") ?: n.hardware
            n.role = d.text("role_name") ?: n.role
            val lat = d.double("latitude")
            val lon = d.double("longitude")
            if (lat != null && lon != null && (lat != 0.0 || lon != 0.0)) {
                n.lat = lat
                n.lon = lon
                n.altitude = d.double("altitude") ?: n.altitude
                if (n.trail.lastOrNull() != lat to lon) n.trail += lat to lon
            }
            for (k in listOf("device_metrics", "environment_metrics")) d.optJSONObject(k)?.let { m -> for (x in m.keys()) m.double(x)?.let { n.metrics[x] = it } }
        }
        return all.values.sortedByDescending { it.last }
    }

    fun airtime(sf: Int, bw: Int, length: Int, cr: Int, preamble: Int, crc: Boolean, explicit: Boolean): Double {
        val symbol = (1 shl sf) * 1000.0 / bw
        val per = if (symbol > 16) sf - 2 else sf
        val rest = 2 * length + (if (crc) 4 else 0) + (if (explicit) 5 else 0) - (sf - 2)
        return (preamble + 4.25 + 8 + if (rest > 0) (rest + per - 1) / per * (cr + 4) else 0) * symbol
    }

    // ---- to other applications

    fun share(from: Context, name: String, type: String, write: (File) -> Unit) {
        scope.launch {
            val uri = withContext(Dispatchers.IO) {
                runCatching {
                    val folder = File(context.cacheDir, "share").apply { mkdirs() }
                    folder.listFiles()?.filter { System.currentTimeMillis() - it.lastModified() > 3_600_000 }?.forEach { it.delete() }
                    val file = File(folder, name)
                    write(file)
                    FileProvider.getUriForFile(context, context.packageName + ".files", file)
                }.onFailure { Log.w("sdr", "not shared", it) }.getOrNull()
            } ?: return@launch
            val send = Intent(Intent.ACTION_SEND).setType(type).putExtra(Intent.EXTRA_STREAM, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            send.clipData = ClipData.newRawUri(null, uri)
            from.startActivity(Intent.createChooser(send, null))
        }
    }

    private fun full(p: LoraPacket) = JSONObject(p.json.toString()).also { j -> query("inspect", "id=${p.id}").takeIf { it.error == null }?.let { j.put("debug", it.json) } }
    fun shareJson(from: Context, packets: List<LoraPacket>) = share(from, if (packets.size == 1) "lora-packet-${packets[0].id}.json" else "lora-packets.json", "application/json") { f ->
        f.writeText(if (packets.size == 1) full(packets[0]).toString(1) else JSONArray(packets.map(::full)).toString())
    }

    fun shareIq(from: Context, p: LoraPacket) = share(from, "lora_packet${p.id}_${p.freq.toLong()}Hz_${2 * p.bw}sps_sf${p.sf}_bw${p.bw}.cu8", "application/octet-stream") { f ->
        check(query("iq", "id=${p.id};path=${f.path}").error == null)
    }

    fun shareRecording(from: Context, r: JSONObject) =
        share(from, "lora_${r.getLong("center_hz")}Hz_${r.getLong("rate")}sps.cu8", "application/octet-stream") { File(r.getString("path")).copyTo(it, true) }

    fun shareCsv(from: Context, packets: List<LoraPacket>) = share(from, "lora-packets.csv", "text/csv") { f ->
        val time = SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss.SSSXXX", Locale.US)
        f.printWriter().use { out ->
            out.println("id,time,modulation,data_rate,freq_hz,bw,sf,snr_db,rssi_dbfs,cfo_hz,airtime_ms,length,crc_ok,payload_hex,symbols,network,summary")
            for (p in packets) {
                val s = p.summary.replace("\"", "\"\"").let { if (it.isNotEmpty() && it[0] in "=+-@") "'$it" else it }        // not a formula
                out.println(listOf(p.id, time.format(Date(p.time)), if (p.hopping) "LR-FHSS" else "LoRa", p.rate, p.freq.toLong(), p.bw, if (p.hopping) "" else p.sf, p.snr, p.json.opt("rssi_db"), p.json.opt("cfo_hz"), p.air, p.length, p.crcOk ?: "", p.payload,
                    p.json.opt("symbols") ?: "", p.network, "\"$s\"").joinToString(","))
            }
        }
    }
}
