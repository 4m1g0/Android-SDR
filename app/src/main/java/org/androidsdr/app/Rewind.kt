package org.androidsdr.app

import android.annotation.SuppressLint
import android.content.ContentValues
import android.content.Context
import android.os.Environment
import android.os.StatFs
import android.provider.MediaStore
import android.util.Log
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
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.abs

/** What the native part tells, see `rewindInfo` in `cpp/jni.cpp`. Slots are blocks of about 27 ms, numbered without end. */
class RewindInfo {
    private val v = DoubleArray(18)
    fun read() = apply { Native.rewindInfo(v) }
    val recording get() = v[0] != 0.0
    val past get() = v[1] != 0.0
    val playing get() = v[2] != 0.0
    val looping get() = v[3] != 0.0
    val error get() = v[4].toInt()
    val oldest get() = v[5].toLong()
    val head get() = v[6].toLong()
    val pos get() = v[7].toLong()
    val from get() = v[8]
    val to get() = v[9]
    val at get() = v[10]
    val loopFrom get() = v[11]
    val loopTo get() = v[12]
    val center get() = v[13]
    val vfo get() = v[14]
    val mode get() = v[15].toInt()
    val dropped get() = v[17].toLong()
}

enum class Saving { NO, YES, DONE, FAILED }

/** Times are Unix milliseconds. [at] and [center] (the band recorded then): null = live. */
data class RewindState(
    val minutes: Int = Rewind.DEFAULT, val ready: Boolean = false, val error: Int = 0, val from: Long = 0, val to: Long = 0, val at: Long? = null, val center: Double? = null,
    val playing: Boolean = false, val marks: List<Long> = emptyList(), val loop: Pair<Long, Long>? = null, val loopStart: Long? = null, val hint: Boolean = false,
    val saving: Saving = Saving.NO, val progress: Float = 0f, val folder: String = "",
)

/** The last minutes of the band of the radio, which go on being recorded while they are heard. The tape itself is `native/core/rewind.cpp`. */
@SuppressLint("StaticFieldLeak")               // the application context
object Rewind {
    const val DEFAULT = 5
    val MINUTES = listOf(0, 5, 10, 15, 30)         // the usual ones; any other up to MOST can be written
    const val MOST = 120
    private const val HIDDEN_MS = 30 * 60_000L

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private lateinit var context: Context
    private val prefs by lazy { context.getSharedPreferences("rewind", Context.MODE_PRIVATE) }
    private val _state = MutableStateFlow(RewindState())
    val state = _state.asStateFlow()
    private val info = RewindInfo()
    private var home: RadioState? = null            // what was tuned when the past began
    private var hidden: Job? = null

    /** What [minutes] take in the storage: each block of IQ has a page more for its spectrum. */
    fun bytes(minutes: Int) = minutes * 60L * AppId.FM.rate * 2 * 33 / 32

    fun init(c: Context) {
        context = c
        scope.launch {
            _state.update { it.copy(minutes = prefs.getInt("keep_minutes", DEFAULT), hint = prefs.getBoolean("hint", true)) }
            configure()
            while (true) {
                refresh()
                delay(if (Radio.state.value.run { phase == Phase.RUNNING && app == AppId.FM }) 100 else 500)
            }
        }
    }

    private fun configure() = Native.rewindConfig(context.cacheDir.path, _state.value.minutes.toDouble())

    fun setMinutes(m: Int) {
        prefs.edit { putInt("keep_minutes", m) }
        _state.update { it.copy(minutes = m) }
        scope.launch { configure() }
    }

    fun seek(time: Long) = act { Native.rewindSeek(time / 1000.0) }
    fun seekSlot(slot: Long) = act { Native.rewindSlot(slot) }
    fun live() = act { Native.rewindLive() }
    fun step(seconds: Int) = _state.value.run { seek((at ?: to) + seconds * 1000L) }

    /** From the present it goes ten seconds back. */
    fun play() = if (_state.value.at == null) step(-10) else act { Native.rewindPlay(!_state.value.playing) }

    /** The first time marks the start, the second one the end, and the third one goes on without repeating. */
    fun loop() {
        val s = _state.value
        val at = s.at ?: return
        when {
            s.loop != null -> act { Native.rewindLoop(0.0, 0.0) }
            s.loopStart == null -> _state.update { it.copy(loopStart = at) }
            else -> act { Native.rewindLoop(minOf(s.loopStart, at) / 1000.0, maxOf(s.loopStart, at) / 1000.0) }
        }
    }

    private fun act(what: () -> Unit) {
        what()
        refresh()
    }

    @Synchronized
    private fun refresh() {
        info.read()
        val radio = Radio.state.value
        val old = _state.value
        val past = info.past
        if (past && home == null) {
            home = radio
            if (old.hint) prefs.edit { putBoolean("hint", false) }
        }
        val marks = Native.rewindMarks().map { (it * 1000).toLong() }
        _state.update {
            it.copy(
                ready = info.head > info.oldest, error = info.error, from = (info.from * 1000).toLong(), to = (info.to * 1000).toLong(),
                at = if (past) (info.at * 1000).toLong() else null, center = if (past) info.center else null, playing = info.playing, marks = marks,
                loop = if (info.looping) (info.loopFrom * 1000).toLong() to (info.loopTo * 1000).toLong() else null,
                loopStart = it.loopStart.takeIf { past && !info.looping && old.loop == null }, hint = it.hint && !past,
            )
        }
        if (radio.app != AppId.FM) { home = null; return }
        fun inside(hz: Double, center: Double) = abs(hz - center) < radio.rate * 0.48
        if (past && !inside(radio.vfo, info.center)) {          // another band was received then: what was heard in it
            Radio.hear(if (inside(info.vfo, info.center)) info.vfo else info.center + radio.rate / 4.0, Mode.entries[info.mode])
        } else if (!past) {
            home?.let { if (!inside(radio.vfo, radio.center)) Radio.hear(it.vfo, it.mode, it.bandwidth) }
            home = null
        }
    }

    /** With nobody looking it stops after a while: it writes about 18 GB an hour, and flash memory wears out. */
    fun visible(on: Boolean) {
        hidden?.cancel()
        if (on) Native.rewindHold(false) else hidden = scope.launch {
            delay(HIDDEN_MS)
            Native.rewindHold(true)
        }
    }

    /** To Music as it sounds with the present settings, or the whole band to Download. */
    fun save(from: Long, to: Long, iq: Boolean) {
        if (_state.value.saving == Saving.YES) return
        val s = Radio.state.value
        val center = _state.value.center ?: s.center
        val folder = (if (iq) Environment.DIRECTORY_DOWNLOADS else Environment.DIRECTORY_MUSIC) + "/AndroidSDR"
        _state.update { it.copy(saving = Saving.YES, progress = 0f, folder = folder) }
        val progress = scope.launch {
            while (true) {
                delay(200)
                _state.update { it.copy(progress = Native.rewindSaved().toFloat()) }
            }
        }
        scope.launch(Dispatchers.IO) {
            val ok = runCatching { write(s, center, from, to, iq, folder) }.onFailure { Log.w("sdr", "not saved", it) }.getOrDefault(false)
            progress.cancel()
            _state.update { it.copy(saving = if (ok) Saving.DONE else Saving.FAILED) }
            delay(6000)
            _state.update { if (it.saving == Saving.YES) it else it.copy(saving = Saving.NO) }
        }
    }

    fun cancelSave() = Native.rewindCancel()

    private fun write(s: RadioState, center: Double, from: Long, to: Long, iq: Boolean, folder: String): Boolean {
        if (iq && StatFs(Environment.getExternalStorageDirectory().path).availableBytes < (to - from) / 1000 * s.rate * 2 + 500_000_000) return false
        val time = SimpleDateFormat("yyyy-MM-dd_HH-mm-ss", Locale.US).format(Date(from))
        val name = if (iq) String.format(Locale.US, "%.4fMHz_%dk_%s.cu8", center / 1e6, s.rate / 1000, time) else String.format(Locale.US, "%.4fMHz_%s_%s.wav", s.vfo / 1e6, s.mode, time)
        val volume = MediaStore.VOLUME_EXTERNAL_PRIMARY
        val resolver = context.contentResolver
        val uri = resolver.insert(if (iq) MediaStore.Downloads.getContentUri(volume) else MediaStore.Audio.Media.getContentUri(volume), ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, name)
            put(MediaStore.MediaColumns.MIME_TYPE, if (iq) "application/octet-stream" else "audio/x-wav")
            put(MediaStore.MediaColumns.RELATIVE_PATH, folder)
            put(MediaStore.MediaColumns.IS_PENDING, 1)
        }) ?: return false
        var ok = false
        try {
            ok = resolver.openFileDescriptor(uri, "rw")?.use {
                Native.rewindSave(it.fd, from / 1000.0, to / 1000.0, iq, center, s.mode.ordinal, s.vfo, s.bandwidth.toDouble(), s.squelch != null, (s.squelch ?: 0).toDouble()) > 0
            } == true
            if (ok) resolver.update(uri, ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }, null, null)
        } finally {
            if (!ok) resolver.delete(uri, null, null)
        }
        return ok
    }
}
