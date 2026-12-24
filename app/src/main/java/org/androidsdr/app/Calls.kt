package org.androidsdr.app

import android.annotation.SuppressLint
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.media.MediaPlayer
import android.provider.MediaStore
import android.util.Log
import androidx.core.content.FileProvider
import androidx.core.content.edit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.max

/** One turn of somebody who talks, in TETRA or DMR. [json]: what the decoder says of it. [path]: its recording, null if there is none (yet). */
data class Call(val key: String, val app: AppId, val json: JSONObject, val path: String? = null, val audio: Double = 0.0, val kept: Boolean = false, val heard: Boolean = false, val live: Boolean = true) {
    val time = (json.getDouble("t_start") * 1000).toLong()
    val slot = json.optInt("slot")
    val seconds = json.optDouble("duration", 0.0)
    val src = json.text("src")
    val dst = json.text("dst")
    val group = json.optBoolean("group")
    val alias = json.text("alias")
    val encrypted = json.optBoolean("encrypted")
    val end get() = time + (max(seconds, audio) * 1000).toLong()
}

data class CallFilter(val text: String = "", val slot: Int = 0, val group: String? = null, val kept: Boolean = false, val unheard: Boolean = false)

/** The recording being heard instead of the present; [position] in ms. */
data class Playback(val call: Call, val position: Long, val playing: Boolean) { val at get() = call.time + position }

/** How long the calls are kept, what they take, and the names of groups and radios: `DMR g 214`, `DMR r 1001`, and `DMR a 1001` for the alias a radio sent. */
data class CallBook(val minutes: Int = 30, val bytes: Long = 0, val names: Map<String, String> = emptyMap()) {
    fun group(app: AppId, id: String?) = names["$app g $id"]
    fun radio(app: AppId, id: String?) = names["$app r $id"] ?: names["$app a $id"]
}

/** The calls heard by TETRA and DMR in every slot, with the recordings of the clear ones, and their player. Encrypted calls are listed and nothing of them is kept. */
@SuppressLint("StaticFieldLeak")               // the application context
object Calls {
    val LENGTHS = listOf(10, 30, 60, 120)
    private const val MAX_BYTES = 300_000_000L          // of those that are not kept: more than five hours
    private const val MAX_CALLS = 3000

    private lateinit var context: Context
    private val main = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private val io = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val prefs by lazy { context.getSharedPreferences("calls", Context.MODE_PRIVATE) }
    private val db by lazy { CallDb(context) }
    val dir by lazy { File(context.filesDir, "calls").apply { mkdirs() } }

    private val lists = listOf(AppId.TETRA, AppId.DMR).associateWith { MutableStateFlow<List<Call>>(emptyList()) }
    private val filters = lists.mapValues { MutableStateFlow(CallFilter()) }
    private val _book = MutableStateFlow(CallBook())
    private val _playback = MutableStateFlow<Playback?>(null)
    val book = _book.asStateFlow()
    val playback = _playback.asStateFlow()
    /** Newest first. */
    fun list(app: AppId): StateFlow<List<Call>> = lists.getValue(app)
    fun filter(app: AppId): StateFlow<CallFilter> = filters.getValue(app)
    fun setFilter(app: AppId, change: (CallFilter) -> CallFilter) = filters.getValue(app).update(change)

    fun init(c: Context) {
        context = c
        val began = System.currentTimeMillis()
        io.launch {
            val names = runCatching { JSONObject(prefs.getString("names", "{}")!!).let { j -> j.keys().asSequence().associateWith { j.getString(it) } } }.getOrDefault(emptyMap())
            _book.update { it.copy(minutes = prefs.getInt("minutes", 30), names = names) }
            load(began)
            while (true) {
                prune()
                delay(15_000)
            }
        }
    }

    @Synchronized private fun load(began: Long) {
        val old = db.all()
        for ((app, list) in lists) list.update { now -> (now + old.filter { it.app == app }).distinctBy { it.key }.sortedByDescending { it.time } }
        val known = old.mapNotNull { it.path }.toSet()          // the rest was left by a process that Android ended
        dir.listFiles()?.filter { it.path !in known && it.lastModified() < began }?.forEach { it.delete() }
    }

    // ---- what arrives, in the control thread of Radio

    /** A `call` or a `recording`. [hearing]: the slot that is being heard. */
    @Synchronized fun message(app: AppId, m: JSONObject, hearing: Int) {
        val j = m.getJSONObject("call")
        val key = "$app ${j.getInt("id")} ${j.get("t_start")}"
        val list = lists.getValue(app)
        val old = list.value.find { it.key == key }
        val c = if (m.getString("type") == "recording") {
            (old ?: Call(key, app, j)).copy(path = m.getString("path"), audio = m.getDouble("audio_s"))
        } else {
            val live = m.getString("event") != "end"
            val heard = old?.heard == true || (_playback.value == null && j.optInt("slot") == hearing && j.optDouble("audio_s", 0.0) > 0)
            Call(key, app, j, old?.path, old?.audio ?: 0.0, old?.kept == true, heard, live)
        }
        c.alias?.let { a -> if (c.src != null && _book.value.names["$app a ${c.src}"] != a) name("$app a ${c.src}", a) }
        put(if (c.encrypted) withoutVoice(c) else c)
        if (c.encrypted && app == AppId.TETRA) forgetVoice(c)
    }

    private fun put(c: Call) {
        lists.getValue(c.app).update { l ->
            val i = l.indexOfFirst { it.key == c.key }
            if (i >= 0) l.toMutableList().also { it[i] = c } else (listOf(c) + l).sortedByDescending { it.time }
        }
        if (!c.live) db.put(c)
    }

    /** The network said late that the call was encrypted: the turns before were taken for clear. */
    private fun forgetVoice(c: Call) {
        val id = c.json.text("call_id")
        for (o in lists.getValue(c.app).value) {
            if (o.path == null || o.encrypted || o.json.optDouble("freq_hz") != c.json.optDouble("freq_hz")) continue
            val other = o.json.text("call_id")
            val same = if (other != null) other == id && o.dst == c.dst && o.end > c.time - 600_000 else o.slot == c.slot && o.end > c.time - 60_000
            if (same) put(withoutVoice(o))
        }
    }

    private fun withoutVoice(c: Call): Call {
        c.path?.let { File(it).delete() }
        if (c.path != null) main.launch { if (_playback.value?.call?.key == c.key) live() }
        return c.copy(path = null, audio = 0.0)
    }

    /** The receiver has stopped: nothing goes on. */
    @Synchronized fun stopped() {
        for (l in lists.values) for (c in l.value) if (c.live) put(c.copy(live = false))
    }

    // ---- what is kept

    @Synchronized private fun prune() {
        val now = System.currentTimeMillis()
        val old = now - _book.value.minutes * 60_000L
        var bytes = 0L
        val playing = _playback.value?.call?.key
        val gone = lists.values.flatMap { it.value }.filter { !it.live && !it.kept && it.key != playing }.sortedByDescending { it.time }.filterIndexed { i, c ->
            bytes += size(c)
            c.end < old || i >= MAX_CALLS || bytes > MAX_BYTES
        }
        remove(gone)
        _book.update { it.copy(bytes = lists.values.sumOf { l -> l.value.sumOf(::size) }) }
    }

    private fun size(c: Call) = if (c.path == null) 0L else 44 + (c.audio * 16_000).toLong()

    private fun remove(gone: List<Call>) {
        if (gone.isEmpty()) return
        val keys = gone.map { it.key }.toSet()
        for (l in lists.values) l.update { all -> all.filter { it.key !in keys } }
        db.delete(keys)
        for (c in gone) c.path?.let { File(it).delete() }
    }

    fun setMinutes(m: Int) {
        _book.update { it.copy(minutes = m) }
        prefs.edit { putInt("minutes", m) }
        io.launch { prune() }
    }

    fun keep(c: Call, on: Boolean) = change(c) { it.copy(kept = on) }

    private fun change(c: Call, how: (Call) -> Call) {
        io.launch { synchronized(this@Calls) { lists.getValue(c.app).value.find { it.key == c.key }?.let { put(how(it)) } } }
    }

    fun erase(c: Call) {
        if (_playback.value?.call?.key == c.key) live()
        io.launch { synchronized(this@Calls) { remove(lists.getValue(c.app).value.filter { it.key == c.key && !it.live }) } }
    }

    fun eraseAll(app: AppId, keptToo: Boolean) {
        live()
        io.launch {
            synchronized(this@Calls) { remove(lists.getValue(app).value.filter { !it.live && (keptToo || !it.kept) }) }
            prune()
        }
    }

    /** An empty name removes it. */
    fun name(key: String, name: String) {
        _book.update { it.copy(names = if (name.isBlank()) it.names - key else it.names + (key to name.trim())) }
        prefs.edit { putString("names", JSONObject(_book.value.names).toString()) }
    }

    // ---- the list on the screen, which is also what is played in a row

    fun matches(c: Call, f: CallFilter, b: CallBook): Boolean {
        if (f.slot != 0 && c.slot != f.slot || f.group != null && c.dst != f.group || f.kept && !c.kept || f.unheard && (c.heard || c.path == null)) return false
        return f.text.isBlank() || listOfNotNull(c.src, c.dst, c.alias, b.group(c.app, c.dst), b.radio(c.app, c.src)).any { it.contains(f.text.trim(), true) }
    }

    /** With a recording, oldest first. */
    private fun playable(app: AppId): List<Call> {
        val f = filters.getValue(app).value
        val b = _book.value
        return lists.getValue(app).value.filter { it.path != null && matches(it, f, b) }.sortedBy { it.time }
    }

    // ---- player, in the main thread. While it has the audio focus the receiver is silent (see Radio), and goes on receiving.

    private val player by lazy { MediaPlayer().apply { setAudioAttributes(SPEECH) } }
    private val audio by lazy { context.getSystemService(AudioManager::class.java) }
    private val focus by lazy {
        AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT).setAudioAttributes(SPEECH).setOnAudioFocusChangeListener {
            if (it == AudioManager.AUDIOFOCUS_LOSS) live() else if (it < 0) pause()
        }.build()
    }
    private var serial = 0                              // of the file being opened: the answers of the ones before are ignored
    private var ready = false
    private var opening: Job? = null
    private var clock: Job? = null

    /** From [from] ms on, and then the ones that follow in the list. [wait]: the finger may still be moving. */
    fun play(c: Call, from: Long = 0, wait: Long = 0) {
        val path = c.path ?: return
        if (_playback.value?.playing != true && audio.requestAudioFocus(focus) != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) return
        val n = ++serial
        ready = false
        _playback.value = Playback(c, from, true)
        Radio.volume()
        opening?.cancel()
        opening = main.launch {
            delay(wait)
            runCatching {
                player.reset()
                player.setAudioAttributes(SPEECH)
                player.setDataSource(path)
                player.setOnPreparedListener {
                    if (n != serial) return@setOnPreparedListener
                    ready = true
                    if (from > 0) it.seekTo(from, MediaPlayer.SEEK_CLOSEST)
                    if (_playback.value?.playing == true) it.start()
                }
                player.setOnCompletionListener { if (n == serial) next() }
                player.setOnErrorListener { _, _, _ -> if (n == serial) next(); true }
                player.prepareAsync()
            }.onFailure { next() }
        }
        clock?.cancel()
        clock = main.launch {
            while (true) {
                delay(100)
                if (ready) _playback.update { p -> if (p?.playing == true) p.copy(position = player.currentPosition.toLong()) else p }
            }
        }
        if (!c.heard) change(c) { it.copy(heard = true) }
    }

    private fun next() {
        val c = _playback.value?.call ?: return
        playable(c.app).firstOrNull { it.time > c.time }?.let { play(it) } ?: live()
    }

    fun pause() {
        if (ready && player.isPlaying) player.pause()
        _playback.update { it?.copy(playing = false) }
    }

    /** The button of the time line: from the present, the last call again. */
    fun toggle(app: AppId) {
        val p = _playback.value ?: return playable(app).lastOrNull()?.let { play(it) } ?: Unit
        if (p.playing) return pause()
        if (audio.requestAudioFocus(focus) != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) return
        _playback.value = p.copy(playing = true)
        if (ready) player.start()
    }

    /** What was on the air at [time], or the first call after it. */
    fun seek(app: AppId, time: Long) {
        val c = playable(app).firstOrNull { it.time + (it.audio * 1000).toLong() > time } ?: return live()
        play(c, max(0, time - c.time), 150)
    }

    fun live() {
        if (_playback.value == null) return
        serial++
        ready = false
        opening?.cancel()
        clock?.cancel()
        player.reset()
        _playback.value = null
        audio.abandonAudioFocusRequest(focus)
        Radio.volume()
    }

    // ---- out of the application

    private fun fileName(c: Call) = listOfNotNull(c.app.name, SimpleDateFormat("yyyy-MM-dd_HH-mm-ss", Locale.US).format(Date(c.time)), "S${c.slot}", c.dst?.let { "to$it" }, c.src?.let { "from$it" })
        .joinToString("_") + ".wav"

    /** Copies the recording to Music; [done] in the main thread. */
    fun save(c: Call, done: (Boolean) -> Unit) {
        main.launch {
            done(withContext(Dispatchers.IO) {
                runCatching {
                    val r = context.contentResolver
                    val uri = r.insert(MediaStore.Audio.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), ContentValues().apply {
                        put(MediaStore.MediaColumns.DISPLAY_NAME, fileName(c))
                        put(MediaStore.MediaColumns.MIME_TYPE, "audio/x-wav")
                        put(MediaStore.MediaColumns.RELATIVE_PATH, "Music/AndroidSDR")
                    })!!
                    runCatching { r.openOutputStream(uri)!!.use { o -> File(c.path!!).inputStream().use { it.copyTo(o) } } }.onFailure { r.delete(uri, null, null) }.getOrThrow()
                }.onFailure { Log.w("sdr", "not saved", it) }.isSuccess
            })
        }
    }

    fun share(c: Call, from: Context) = share(from, fileName(c), "audio/x-wav") { File(c.path!!).copyTo(it, true) }

    /** The calls on the screen as a table, with the columns of web-sdr. */
    fun shareTable(app: AppId, from: Context) {
        val f = filters.getValue(app).value
        val b = _book.value
        val calls = lists.getValue(app).value.filter { matches(it, f, b) }
        val columns = listOf("id", "t_start", "duration", "freq_hz", "mode", "cc", "slot", "group", "dst", "src", "alias", "emergency", "broadcast", "encrypted", "alg", "key_id", "late_entry", "gps",
            "level_db", "offset_hz", "ber", "audio_s", "end")
        val time = SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssXXX", Locale.US)
        share(from, "${app.name.lowercase(Locale.US)}-calls.csv", "text/csv") { file ->
            file.printWriter().use { out ->
                out.println((columns + listOf("group_name", "radio_name")).joinToString(","))
                for (c in calls) out.println((columns.map { if (it == "t_start") time.format(Date(c.time)) else c.json.text(it).orEmpty() } +
                    listOf(b.group(app, c.dst).orEmpty(), b.radio(app, c.src).orEmpty())).joinToString(",", transform = ::cell))
            }
        }
    }

    /** Text received off the air must not become a formula of the spreadsheet. */
    private fun cell(v: String): String {
        val safe = if (v.isNotEmpty() && v[0] in "=+-@\t\r" && v.toDoubleOrNull() == null) "'$v" else v
        return if (safe.any { it in ",\"\n\r" }) "\"" + safe.replace("\"", "\"\"") + "\"" else safe
    }

    private fun share(from: Context, name: String, type: String, write: (File) -> Unit) {
        main.launch {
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
            send.clipData = android.content.ClipData.newRawUri(null, uri)
            from.startActivity(Intent.createChooser(send, null))
        }
    }

    private val SPEECH get() = AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build()
}

private class CallDb(context: Context) : SQLiteOpenHelper(context, "calls.db", null, 1) {
    override fun onCreate(db: SQLiteDatabase) = db.execSQL("CREATE TABLE call (id TEXT PRIMARY KEY, app TEXT, json TEXT, path TEXT, audio REAL, kept INTEGER, heard INTEGER)")
    override fun onUpgrade(db: SQLiteDatabase, oldVersion: Int, newVersion: Int) = Unit

    fun put(c: Call) {
        writableDatabase.replace("call", null, ContentValues().apply {
            put("id", c.key); put("app", c.app.name); put("json", c.json.toString()); put("path", c.path); put("audio", c.audio); put("kept", c.kept); put("heard", c.heard)
        })
    }

    fun delete(keys: Collection<String>) {
        val db = writableDatabase
        db.beginTransaction()
        try {
            for (k in keys) db.delete("call", "id = ?", arrayOf(k))
            db.setTransactionSuccessful()
        } finally {
            db.endTransaction()
        }
    }

    fun all(): List<Call> = readableDatabase.rawQuery("SELECT id, app, json, path, audio, kept, heard FROM call", null).use { c ->
        buildList {
            while (c.moveToNext()) runCatching {
                add(Call(c.getString(0), AppId.valueOf(c.getString(1)), JSONObject(c.getString(2)), c.getString(3), c.getDouble(4), c.getInt(5) != 0, c.getInt(6) != 0, false))
            }
        }
    }
}
