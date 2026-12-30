package org.lizardapps.sdr

import android.content.Context
import androidx.core.content.edit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import org.json.JSONObject
import java.util.WeakHashMap

/** What is being looked at: [at] null = live. [speed]: how many seconds of the past go by in each one. */
data class Past(val at: Long? = null, val playing: Boolean = false, val speed: Int = 10, val minutes: Int = 30)

/** The last [Past.minutes] of the maps, and the moment of them that is on the screen. In memory only: closing the application erases it. */
object History {
    val LENGTHS = listOf(10, 30, 60, 120)
    val SPEEDS = listOf(1, 10, 60)

    private class Point(val time: Long, val lat: Double?, val lon: Double?, val course: Double?, val values: DoubleArray, val json: JSONObject, val name: String)

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val maps = HashMap<AppId, LinkedHashMap<String, ArrayDeque<Point>>>()
    private val whole = WeakHashMap<JSONObject, Long>()         // when each one arrived
    private val _past = MutableStateFlow(Past())
    val past = _past.asStateFlow()
    private var player: Job? = null
    private lateinit var context: Context
    private val prefs by lazy { context.getSharedPreferences("history", Context.MODE_PRIVATE) }

    /** The numbers that change from one point to the next; the rest is taken from the last full message. */
    private fun keys(app: AppId) = when (app) {
        AppId.ADSB -> listOf("alt_baro", "gs", "track", "baro_rate")
        AppId.SONDE -> listOf("alt_m", "climb", "speed", "heading")
        else -> listOf("speed", "course", "heading")
    }

    fun init(c: Context) {
        context = c
        _past.update { it.copy(minutes = prefs.getInt("minutes", 30)) }
    }

    fun setMinutes(m: Int) {
        _past.update { it.copy(minutes = m) }
        prefs.edit { putInt("minutes", m) }
    }

    fun oldest(now: Long) = now - _past.value.minutes * 60_000L

    @Synchronized fun add(app: AppId, targets: List<Target>, now: Long) {
        val all = maps.getOrPut(app) { LinkedHashMap() }
        val keys = keys(app)
        for (t in targets) {
            val track = all.getOrPut(t.id) { ArrayDeque() }
            val last = track.lastOrNull()
            if (last != null && now - last.time < if (last.lat == t.lat && last.lon == t.lon) 10_000 else 2_000) continue
            // Whole messages are heavy: one each half minute, or when the target changes its name.
            val full = last == null || last.name != t.name || now - (whole[last.json] ?: 0) > 30_000
            val json = if (full) t.json.also { whole[it] = now } else last.json
            track.addLast(Point(now, t.lat, t.lon, t.course, DoubleArray(keys.size) { t.json.double(keys[it]) ?: Double.NaN }, json, t.name))
        }
        val old = oldest(now)
        val i = all.values.iterator()
        while (i.hasNext()) {
            val track = i.next()
            while (track.isNotEmpty() && track.first().time < old) track.removeFirst()
            if (track.isEmpty()) i.remove()
        }
    }

    /** From the first thing received to the last one. Null if there is nothing yet. */
    @Synchronized fun range(app: AppId): Pair<Long, Long>? {
        val all = maps[app]?.values?.filter { it.isNotEmpty() }.orEmpty()
        return if (all.isEmpty()) null else all.minOf { it.first().time } to all.maxOf { it.last().time }
    }

    /** The map as it was. */
    @Synchronized fun map(app: AppId, at: Long): MapState {
        val keep = if (app == AppId.ADSB || app == AppId.SONDE) 60_000L else 600_000L
        val keys = keys(app)
        val targets = maps[app].orEmpty().mapNotNull { (id, track) ->
            var k = track.binarySearch { it.time.compareTo(at) }
            if (k < 0) k = -k - 2
            val p = track.getOrNull(k)?.takeIf { at - it.time <= keep } ?: return@mapNotNull null
            val json = JSONObject()
            for (name in p.json.keys()) json.put(name, p.json.get(name))
            for ((i, name) in keys.withIndex()) if (p.values[i].isNaN()) json.remove(name) else json.put(name, p.values[i])
            val trail = ArrayList<Pair<Double, Double>>()
            for (i in maxOf(0, k - 300)..k) track[i].run { if (lat != null && lon != null && trail.lastOrNull() != lat to lon) trail.add(lat to lon) }
            Target(id, p.name, p.lat, p.lon, p.course, json, if (json.has("mark")) emptyList() else trail)
        }
        return MapState(targets, JSONObject())
    }

    fun seek(at: Long) = _past.update { it.copy(at = at) }

    fun live() {
        player?.cancel()
        _past.update { it.copy(at = null, playing = false) }
    }

    fun setSpeed(s: Int) = _past.update { it.copy(speed = s) }

    /** Plays from the moment shown, or the last minutes if it was live. It becomes live when it catches up. */
    fun play(from: Long) {
        player?.cancel()
        if (_past.value.playing) return _past.update { it.copy(playing = false) }
        _past.update { it.copy(at = it.at ?: from, playing = true) }
        player = scope.launch {
            while (true) {
                delay(200)
                val s = _past.value
                val next = (s.at ?: break) + 200L * s.speed
                if (next >= System.currentTimeMillis()) break
                _past.update { if (it.at == null) it else it.copy(at = it.at + 200L * it.speed) }
            }
            _past.update { it.copy(at = null, playing = false) }
        }
    }
}
