package org.androidsdr.app

import android.annotation.SuppressLint
import android.content.Context
import android.os.SystemClock
import androidx.annotation.StringRes
import androidx.core.content.edit
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.util.Locale
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * What the user chose; all of it off until switched on. [licensed]: the answer to "do you have an amateur callsign?", null = not asked yet. Without one the network is
 * only read. [upload] needs [licensed], a [callsign] (with its SSID) and the right [passcode].
 */
data class IsSettings(val show: Boolean = false, val radiusKm: Int = 100, val licensed: Boolean? = null, val callsign: String = "", val passcode: Int? = null, val upload: Boolean = false,
    val sharePosition: Boolean = false)

enum class IsLink { OFF, CONNECTING, READING, VERIFIED, REFUSED }

/** [targets]: the stations others receive, as [Feeds.map] gives them for APRS, with `"net": true` in the json. */
data class IsState(val settings: IsSettings = IsSettings(), val link: IsLink = IsLink.OFF, val server: String? = null, val targets: List<Target> = emptyList(), val uploaded: Int = 0, val error: String? = null)

/** Optional link with the APRS Internet Service: the stations around, and a receive-only gate for the packets heard here. */
@SuppressLint("StaticFieldLeak")               // the application context
object AprsIs {
    private const val TICK_MS = 200
    private const val CONNECT_MS = 15_000
    private const val LOGIN_MS = 20_000L
    private const val SILENT_MS = 90_000L               // servers send a comment about every 20 s
    private const val RETRY_MAX_MS = 300_000L
    private const val SETTLED_MS = 60_000L              // a link that lasted this long starts the delays again
    private const val SETTLE_MS = 1_000L                // while the user types, no new connection for each letter
    private const val LINGER_MS = 2_000L                // the screen turning is not somebody leaving
    private const val LIST_MS = 1_000L                  // at most one update of the map each second
    private const val AGE_MS = 5_000L                   // and one anyway, for the ages
    private const val HOUR_S = 3600
    private const val MAX_TARGETS = 500
    private const val MAX_LINE = 512                    // bytes, with the CR LF
    private const val DUPLICATE_MS = 30_000L
    private const val BEACON_MIN_MS = 20 * 60_000L
    private const val BEACON_MAX_MS = 30 * 60_000L
    private const val TOCALL = "APZASD"                 // APZ: experimental software
    private val NOT_GATED = setOf("TCPIP", "TCPXX", "NOGATE", "RFONLY")
    private val CALL = Regex("[A-Z0-9]{1,3}[0-9][A-Z]{1,4}(-[A-Z0-9]{1,2})?")
    private val INNER = Regex("[A-Za-z0-9-]{1,9}>[A-Za-z0-9-]{1,9}(,[A-Za-z0-9*-]{1,10})*")   // the header of a third-party packet

    private val _state = MutableStateFlow(IsState())
    val state: StateFlow<IsState> = _state.asStateFlow()

    /** Where it connects. The tests put a server of their own; no test may reach the real network. */
    @Volatile internal var address: Pair<String, Int> = "rotate.aprs2.net" to 14580

    // For the tests: the receiver's place, whether there is reception, what it hears itself and the first delay before trying again.
    @Volatile internal var home: () -> Pair<Double, Double>? = { Feeds.home.value }
    @Volatile internal var receiving: () -> Boolean = { Radio.state.value.run { app == AppId.APRS && phase == Phase.RUNNING && !demo } }
    @Volatile internal var heard: () -> Set<String> = { Feeds.map(AppId.APRS).value.targets.mapTo(HashSet()) { it.id } }
    @Volatile internal var retryMs = 5_000L

    private lateinit var context: Context
    private val prefs by lazy { context.getSharedPreferences("aprsis", Context.MODE_PRIVATE) }
    private val wake = LinkedBlockingQueue<Unit>(1)
    private val outgoing = LinkedBlockingQueue<ByteArray>(50)
    private val sent = HashMap<String, Long>()          // source, destination and information -> when; guarded by itself
    @Volatile private var watched = false
    @Volatile private var unwatched: Long? = null       // since when
    @Volatile private var changed: Long? = null         // the settings
    @Volatile private var failures = 0
    @Volatile private var dirty = false
    @Volatile private var beacon: Long? = null          // when the next one may go
    private var listed = 0L                             // of the network thread, as the two that follow
    private var filtered: String? = null

    /** What a connection is made for; another one is needed when it changes. [pass]: only to send. [filter]: only to read. */
    private data class Want(val address: Pair<String, Int>, val call: String, val pass: Int?, val filter: String?)

    fun init(c: Context) {
        val first = !::context.isInitialized
        context = c.applicationContext
        val s = IsSettings(prefs.getBoolean("show", false), prefs.getInt("radius_km", 100), if (prefs.contains("licensed")) prefs.getBoolean("licensed", false) else null,
            prefs.getString("callsign", "")!!, if (prefs.contains("passcode")) prefs.getInt("passcode", 0) else null, prefs.getBoolean("upload", false), prefs.getBoolean("share_position", false))
        _state.update { it.copy(settings = allowed(s)) }
        if (first) thread(name = "aprs-is", isDaemon = true) { run() }
    }

    fun set(change: (IsSettings) -> IsSettings) {
        synchronized(this) {
            val old = _state.value.settings
            val s = allowed(change(old))
            val other = !s.show || s.radiusKm != old.radiusKm
            _state.update { it.copy(settings = s, error = null, targets = if (other) emptyList() else it.targets) }
            if (other) Native.aprsNetClear()
            if (!s.upload) outgoing.clear()
            prefs.edit {
                putBoolean("show", s.show); putInt("radius_km", s.radiusKm); putString("callsign", s.callsign); putBoolean("upload", s.upload); putBoolean("share_position", s.sharePosition)
                if (s.licensed == null) remove("licensed") else putBoolean("licensed", s.licensed)
                if (s.passcode == null) remove("passcode") else putInt("passcode", s.passcode)
            }
            changed = now()
            failures = 0
        }
        wake.offer(Unit)
    }

    /** Nothing may be sent without a licence, a callsign and its passcode, whatever was asked. */
    private fun allowed(s: IsSettings): IsSettings {
        val call = s.callsign.trim().uppercase(Locale.US).take(9)
        val upload = s.upload && s.licensed == true && matches(call, s.passcode)
        return s.copy(callsign = call, radiusKm = s.radiusKm.coerceIn(1, 1000), upload = upload, sharePosition = s.sharePosition && upload)
    }

    /** Whether [callsign] looks like an amateur callsign, with or without SSID. */
    fun valid(callsign: String): Boolean = callsign.length <= 9 && CALL.matches(callsign.uppercase(Locale.US))

    /** Whether [passcode] is the one of [callsign]. */
    fun matches(callsign: String, passcode: Int?): Boolean {
        if (passcode == null || !valid(callsign)) return false
        var hash = 0x73e2
        callsign.substringBefore('-').uppercase(Locale.US).forEachIndexed { i, c -> hash = hash xor if (i % 2 == 0) c.code shl 8 else c.code }
        return passcode == hash and 0x7fff
    }

    /** The APRS screen is on the screen or not: it reads only while it is. The gate works while there is reception. */
    fun watching(on: Boolean) {
        if (!on && watched) unwatched = now()
        watched = on
        wake.offer(Unit)
    }

    /** As new: no connection wanted by the screen, nothing received or sent. For the tests. */
    internal fun reset() {
        synchronized(this) {
            watched = false
            unwatched = null
            changed = null
            failures = 0
            beacon = null
            outgoing.clear()
            synchronized(sent) { sent.clear() }
            Native.aprsNetClear()
            _state.update { IsState(it.settings) }
        }
        wake.offer(Unit)
    }

    // ---- what is heard here

    /** A packet of the decoder, `type` "packet" of `native/core/aprs.cpp`, from Radio's thread. What comes from a [demo] or a recording is never sent. */
    fun received(m: JSONObject, demo: Boolean) {
        val src = m.optString("src")
        // Drop from the map of the others what is now heard here.
        if (_state.value.targets.any { it.id == src }) _state.update { st -> st.copy(targets = st.targets.filter { it.id != src }) }
        val s = _state.value.settings
        if (demo || !s.upload || _state.value.link != IsLink.VERIFIED) return       // no link: dropped, never sent late
        val hex = m.optString("info_hex")
        if (hex.isEmpty() || hex.length % 2 != 0) return
        val info = ByteArray(hex.length / 2) { hex.substring(2 * it, 2 * it + 2).toInt(16).toByte() }
        val line = gateLine(src, m.optString("dst"), m.optString("path"), info, s.callsign) ?: return
        synchronized(sent) {
            val now = now()
            sent.values.removeAll { now - it >= DUPLICATE_MS }
            // The same packet by another way is the same packet: the path does not count.
            val text = String(line, Charsets.ISO_8859_1)
            val key = text.substringBefore(',').substringBefore(':') + text.substring(text.indexOf(':'))
            if (key in sent) return
            if (outgoing.offer(line)) sent[key] = now
        }
    }

    /**
     * The line of a receive-only gate for a packet heard on the air, or null if it must not be passed to the Internet
     * (https://www.aprs-is.net/IGateDetails.aspx). The information field goes byte for byte, up to a line end.
     */
    private fun gateLine(src: String, dst: String, path: String, info: ByteArray, gate: String): ByteArray? {
        var header = "$src>$dst" + if (path.isEmpty()) "" else ",$path"
        var data = info.copyOf(info.indexOfFirst { it == '\r'.code.toByte() || it == '\n'.code.toByte() }.let { if (it < 0) info.size else it })
        if (barred(header)) return null
        if (data.firstOrNull() == '}'.code.toByte()) {              // third party: only what it carries goes, if it never was on the Internet
            val inner = String(data, 1, data.size - 1, Charsets.ISO_8859_1)
            val colon = inner.indexOf(':')
            if (colon < 0 || !INNER.matches(inner.substring(0, colon))) return null
            header = inner.substring(0, colon)
            if (barred(header)) return null
            data = inner.substring(colon + 1).toByteArray(Charsets.ISO_8859_1)
        }
        // Nothing to say, a general query, or a packet inside a packet inside a packet.
        if (data.isEmpty() || data[0] == '?'.code.toByte() || data[0] == '}'.code.toByte()) return null
        val line = "$header,qAO,$gate:".toByteArray(Charsets.US_ASCII) + data + "\r\n".toByteArray()
        return line.takeIf { it.size <= MAX_LINE }
    }

    private fun barred(header: String) = header.substringAfter('>').split(',').drop(1).any { it.trimEnd('*').substringBefore('-') in NOT_GATED || it.startsWith("qA") }

    // ---- the link, all on a thread of its own

    private fun now() = SystemClock.elapsedRealtime()
    private fun reading() = _state.value.settings.show && (watched || unwatched?.let { now() - it < LINGER_MS } == true)
    private fun gating() = _state.value.settings.upload && receiving()
    private fun settled() = changed?.let { now() - it >= SETTLE_MS } != false

    private fun want(): Want? {
        val s = _state.value.settings
        val gate = gating()
        // A tenth of a degree, not the receiver's place.
        val filter = home()?.takeIf { reading() }?.let { String.format(Locale.US, "r/%.1f/%.1f/%d", (it.first * 10).roundToInt() / 10.0, (it.second * 10).roundToInt() / 10.0, s.radiusKm) }
        if (!gate && filter == null) return null
        return Want(address, if (s.licensed == true && valid(s.callsign)) s.callsign else "N0CALL", s.passcode.takeIf { gate }, filter)
    }

    private fun run() {
        while (true) {
            val w = runCatching { want() }.getOrNull()
            if (w == null || !settled()) {
                if (w == null) off()
                publish()
                // Asleep for good while nothing can make a connection wanted.
                if (w == null && !reading() && !_state.value.settings.upload && _state.value.targets.isEmpty()) wake.take() else wake.poll(TICK_MS.toLong(), TimeUnit.MILLISECONDS)
                continue
            }
            val start = now()
            try {
                session(w)
            } catch (e: Exception) {
                if (now() - start >= SETTLED_MS) failures = 0
                val delay = (retryMs shl failures.coerceAtMost(10)).coerceAtMost(RETRY_MAX_MS)
                failures++
                outgoing.clear()
                val again = now() + delay
                _state.update { it.copy(link = IsLink.OFF, server = null, error = text(if (e is SocketTimeoutException) R.string.is_error_silent else R.string.is_error_network)) }
                while (now() < again && failures > 0 && want() == w) {         // another wish, or new settings, do not wait
                    publish()
                    wake.poll(TICK_MS.toLong(), TimeUnit.MILLISECONDS)
                }
            }
        }
    }

    /** Nothing to connect for: says why, if it is that the place is not set. */
    private fun off() {
        val error = if (reading() && home() == null) text(R.string.is_error_no_position) else null
        _state.update { it.copy(link = IsLink.OFF, server = null, error = error) }
    }

    private fun text(@StringRes id: Int) = context.getString(id)

    /** One connection, until something else is wanted. Throws if it breaks. */
    private fun session(w: Want) {
        if (w.filter != null && w.filter != filtered) {                 // another place or radius: what was around there is not wanted
            if (filtered != null) Native.aprsNetClear()
            filtered = w.filter
        }
        val here = if (reading() && home() == null) text(R.string.is_error_no_position) else null
        _state.update { it.copy(link = IsLink.CONNECTING, server = null, error = here) }
        outgoing.clear()
        Socket().use { socket ->
            socket.connect(InetSocketAddress(w.address.first, w.address.second), CONNECT_MS)
            socket.soTimeout = TICK_MS
            val out = socket.getOutputStream()
            val version = context.packageManager.getPackageInfo(context.packageName, 0).versionName ?: "0"
            val login = "user ${w.call} pass ${w.pass ?: -1} vers AndroidSDR $version" + (w.filter?.let { " filter $it" } ?: "")
            out.write("$login\r\n".toByteArray(Charsets.US_ASCII))
            val input = socket.getInputStream()
            val buffer = ByteArray(4096)
            val line = ByteArrayOutputStream()
            val start = now()
            var last = start
            var logged = false
            while (!settled() || want() == w) {
                val n = try { input.read(buffer) } catch (_: SocketTimeoutException) { 0 }
                if (n < 0) throw IOException("closed by the server")
                if (n > 0) last = now() else if (now() - last > SILENT_MS) throw SocketTimeoutException()
                if (!logged && now() - start > LOGIN_MS) throw SocketTimeoutException()
                for (i in 0 until n) when (val b = buffer[i]) {
                    '\n'.code.toByte() -> {
                        logged = take(line.toByteArray(), w) || logged
                        line.reset()
                    }
                    '\r'.code.toByte() -> {}
                    else -> if (line.size() < 2 * MAX_LINE) line.write(b.toInt())
                }
                send(out, w)
                publish()
            }
        }
        outgoing.clear()
    }

    /** A line of the server. True if it is the answer to the login. */
    private fun take(line: ByteArray, w: Want): Boolean {
        if (line.isEmpty()) return false
        if (line[0] != '#'.code.toByte()) {
            if (w.filter != null && reading()) synchronized(this) {
                if (_state.value.settings.show) Native.aprsNetLine(line, System.currentTimeMillis() / 1000.0)
                dirty = true
            }
            return false
        }
        // # logresp CALL verified, server NAME
        val words = String(line, Charsets.ISO_8859_1).split(' ', ',').filter { it.isNotEmpty() }
        if (words.getOrNull(1) != "logresp") return false
        val link = if (w.pass == null) IsLink.READING else if (words.getOrNull(3) == "verified") IsLink.VERIFIED else IsLink.REFUSED
        val server = words.indexOf("server").takeIf { it >= 0 }?.let { words.getOrNull(it + 1) }
        outgoing.clear()
        _state.update { it.copy(link = link, server = server, error = if (link == IsLink.REFUSED) text(R.string.is_error_refused) else it.error) }
        return true
    }

    private fun send(out: java.io.OutputStream, w: Want) {
        // Another callsign was just written: not on this login.
        if (w.pass == null || _state.value.link != IsLink.VERIFIED || w.call != _state.value.settings.callsign) return
        while (true) {
            val line = outgoing.poll() ?: break
            if (!_state.value.settings.upload) return
            out.write(line)
            _state.update { it.copy(uploaded = it.uploaded + 1) }
        }
        // The place of the gate, if the user wants it told: now and then, also across new connections.
        val s = _state.value.settings
        if (!s.sharePosition || beacon?.let { now() < it } == true) return
        val (lat, lon) = home() ?: return
        fun degrees(v: Double, digits: Int) = (abs(v) * 100).roundToInt().let { String.format(Locale.US, "%0${digits}d%05.2f", it / 100, it % 100 * 0.6) }    // to 0.01°, about 1 km
        // R over &: a gate that only receives.
        val position = "!${degrees(lat, 2)}${if (lat < 0) "S" else "N"}R${degrees(lon, 3)}${if (lon < 0) "W" else "E"}&AndroidSDR receive-only gate"
        out.write("${w.call}>$TOCALL,TCPIP*:$position\r\n".toByteArray(Charsets.US_ASCII))
        beacon = now() + (BEACON_MIN_MS..BEACON_MAX_MS).random()
    }

    /** The table of the network as the map wants it, not more often than once a second. */
    private fun publish() {
        val now = now()
        if (now - listed < LIST_MS || !dirty && now - listed < AGE_MS) return
        val here = home()
        synchronized(this) {
            if (!_state.value.settings.show || here == null) return
            listed = now
            dirty = false
            val seconds = System.currentTimeMillis() / 1000.0
            val list = JSONArray(String(Native.aprsNetList(here.first, here.second, seconds, seconds - HOUR_S), Charsets.UTF_8))
            if (list.length() == 0 && _state.value.targets.isEmpty()) return
            val mine = heard()
            val targets = list.objects().asSequence().mapNotNull { t ->
                val id = t.text("call") ?: return@mapNotNull null
                val lat = t.double("lat") ?: return@mapNotNull null
                val lon = t.double("lon") ?: return@mapNotNull null
                if (id in mine) return@mapNotNull null
                val track = t.optJSONArray("track")?.let { a -> List(a.length()) { a.getJSONArray(it).run { getDouble(0) to getDouble(1) } } } ?: listOf(lat to lon)
                Target(id, id, lat, lon, t.double("course"), t.put("net", true), track)
            }.take(MAX_TARGETS).toList()
            _state.update { it.copy(targets = targets) }
        }
    }
}
