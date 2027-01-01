package org.lizardapps.sdr

import android.app.Application
import android.content.Context
import android.content.Intent
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbManager
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.util.Log
import androidx.annotation.StringRes
import androidx.core.content.ContextCompat
import androidx.core.content.edit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import org.json.JSONObject
import java.util.Locale
import java.util.concurrent.Executors
import kotlin.math.abs

class App : Application() {
    override fun onCreate() {
        super.onCreate()
        Radio.init(this)
    }
}

/** Order as in `runner()` of `cpp/jni.cpp`. [frequency] is the tuned one the first time; null if the application tunes by itself. */
enum class AppId(@param:StringRes val title: Int, val icon: String, val rate: Int, val frequency: Double?, val gain: Int, val demo: Boolean) {
    FM(R.string.app_fm, "📻", 2_400_000, 100.1e6, -1, true),
    SWEEP(R.string.app_sweep, "📊", 2_400_000, null, 300, true),
    SCANNER(R.string.app_scanner, "🎙️", 2_400_000, null, 300, true),
    ADSB(R.string.app_adsb, "✈️", 2_000_000, null, 400, false),
    AIS(R.string.app_ais, "🚢", 1_024_000, null, 400, false),
    TETRA(R.string.app_tetra, "📡", 1_024_000, 392.1e6, -1, false),
    DMR(R.string.app_dmr, "📟", 1_024_000, 446.15625e6, -1, false),
    LORA(R.string.app_lora, "〰️", 1_024_000, 868.1e6, 400, false),
    ANTENNA(R.string.app_antenna, "📶", 1_024_000, 446.1e6, 200, false),
    APRS(R.string.app_aprs, "📍", 1_024_000, 144.8e6, -1, false),
    SONDE(R.string.app_sonde, "🎈", 2_400_000, 403e6, 400, false),
    ISM(R.string.app_ism, "🌡️", 1_024_000, 433.92e6, 400, false),
    SAT(R.string.app_sat, "🛰️", 1_024_000, 137.1e6, 400, false);

    /** The whole band is received at once: the dial moves it. */
    val whole get() = this == SONDE || this == ISM
}

/** Order as in the C++ `Mode`. Bandwidths in Hz, the first one is the default. */
enum class Mode(val bandwidths: List<Int>, val step: Int) {
    WFM(listOf(200_000, 150_000, 100_000), 100_000),
    NFM(listOf(12_500, 25_000, 8_000), 12_500),
    AM(listOf(10_000, 6_000, 8_333), 5_000),
    USB(listOf(2_400, 1_800, 3_000), 100),
    LSB(listOf(2_400, 1_800, 3_000), 100),
}

enum class Phase { IDLE, STARTING, RUNNING }

data class RadioState(
    val app: AppId = AppId.FM,
    val phase: Phase = Phase.IDLE,
    val demo: Boolean = false, val fileRate: Int? = null,
    val name: String = "",
    @param:StringRes val message: Int = R.string.idle,
    val error: String? = null,                  // text from the native code, shown instead of [message]
    val center: Double = 99.5e6,
    val vfo: Double = 100.1e6,
    val mode: Mode = Mode.WFM,                  // mode, bandwidth and squelch: FM only
    val bandwidth: Int = Mode.WFM.bandwidths[0],
    val squelch: Int? = null,                   // dBFS
    val stepChoice: Int = 0,                    // FM: tuning step in Hz, 0 = the one of the mode
    val deemphasis: Int = 50,                   // WFM, microseconds; 0 = none
    val gain: Int = -1,                         // tenths of dB, -1 = automatic
    val gains: List<Int> = emptyList(),
    val ppm: Int = 0,
    val bias: Boolean = false,
    val lowest: Double = 500e3,                 // what the last receiver can tune
    val highest: Double = 1766e6,
) {
    val rate get() = if (demo && fileRate != null) fileRate else if (app == AppId.LORA && !demo) Lora.rate else app.rate            // LoRa: what its channel plan needs
    val step get() = when (app) { AppId.FM -> if (stepChoice > 0) stepChoice else mode.step; AppId.TETRA, AppId.LORA -> 25_000; AppId.SONDE -> 500_000; AppId.ISM -> 10_000; else -> 12_500 }
    /** Width of the tuned signal and where it starts, from [vfo]. */
    val width get() = when (app) { AppId.FM -> bandwidth; AppId.TETRA -> 25_000; AppId.LORA -> Lora.state.value.width; AppId.ANTENNA -> Antennas.width; AppId.SONDE -> 2_000_000; AppId.ISM -> 900_000
        AppId.SAT -> when (Satellites.state.value.mode) { "lrpt" -> 150_000; "apt" -> 40_000; else -> 16_000 }; else -> 12_500 }
    val low get() = if (app == AppId.FM && mode == Mode.USB) 0.0 else if (app == AppId.FM && mode == Mode.LSB) -width.toDouble() else -width / 2.0
}

fun isRtl(d: UsbDevice) = d.vendorId == 0x0bda && d.productId in listOf(0x2832, 0x2838)
/** One and Pro (the same number), Jawbreaker and rad1o. */
fun isHackrf(d: UsbDevice) = d.vendorId == 0x1d50 && d.productId in listOf(0x6089, 0x604b, 0xcc15)

/** Owner of the receiver. It lives in the process, not in the activity, so it goes on with the screen off. */
object Radio {
    private val control = Executors.newSingleThreadExecutor { Thread(it, "radio-control") }.asCoroutineDispatcher()
    private val scope = CoroutineScope(SupervisorJob() + control)
    private val _state = MutableStateFlow(RadioState())
    val state = _state.asStateFlow()
    private lateinit var app: Application
    private var connection: UsbDeviceConnection? = null
    private val retunes = Channel<Unit>(Channel.CONFLATED)
    private val prefs by lazy { app.getSharedPreferences("radio", Context.MODE_PRIVATE) }

    private val audio by lazy { app.getSystemService(AudioManager::class.java) }
    private val focus by lazy {
        AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build())
            .setOnAudioFocusChangeListener { focused = it; volume() }
            .build()
    }
    @Volatile private var focused = AudioManager.AUDIOFOCUS_GAIN

    /** Music gives way to another application until this one is on the screen again; the calls are heard over it. */
    fun volume() = Native.setVolume(when {
        Calls.playback.value != null -> 0f                                      // a recording is being heard
        focused == AudioManager.AUDIOFOCUS_GAIN -> 1f
        focused == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK -> 0.3f
        focused == AudioManager.AUDIOFOCUS_LOSS && _state.value.app != AppId.FM -> 1f
        else -> 0f
    })

    /** Android does not give it back after another application has taken it for good. */
    fun takeAudio() {
        if (_state.value.phase == Phase.IDLE || focused != AudioManager.AUDIOFOCUS_LOSS) return
        if (audio.requestAudioFocus(focus) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED) focused = AudioManager.AUDIOFOCUS_GAIN
        volume()
    }

    fun init(application: Application) {
        app = application
        val mode = Mode.entries.getOrElse(prefs.getInt("mode", 0)) { Mode.WFM }
        _state.value = RadioState(
            mode = mode, bandwidth = prefs.getInt("bandwidth", mode.bandwidths[0]), ppm = prefs.getInt("ppm", 0),
            squelch = prefs.getInt("squelch", 0).takeIf { it != 0 }, deemphasis = prefs.getInt("deemphasis", 50),
        ).inApp(AppId.entries.getOrElse(prefs.getInt("app", 0)) { AppId.FM })     // the bias tee is not remembered: it feeds the antenna connector
        Feeds.init(app)
        Satellites.init(app)
        Antennas.init(app)
        Rewind.init(app)
        History.init(app)
        TetraCodec.init(app.noBackupFilesDir)
        scope.launch { state.map { it.app to it.phase }.distinctUntilChanged().collect { if (it.first == AppId.TETRA) TetraCodec.prepare() } }
        scope.launch { for (x in retunes) if (_state.value.phase == Phase.RUNNING) Native.tune(_state.value.center) }
        scope.launch {
            val s = DoubleArray(8)
            while (true) {
                delay(100)
                if (_state.value.phase != Phase.RUNNING) continue
                takeMessages()
                Native.status(s)
                if (s[1] != 0.0) halt(R.string.lost)
            }
        }
    }

    private fun takeMessages() {
        while (true) {
            val m = Native.nextMessage() ?: break
            runCatching { Feeds.message(_state.value.app, JSONObject(String(m))) }.onFailure { Log.w("sdr", "message ignored", it) }
        }
    }

    private fun RadioState.inApp(id: AppId): RadioState {
        val f = id.frequency?.let { prefs.getLong(if (id == AppId.FM) "vfo" else "vfo_$id", it.toLong()).toDouble() } ?: 0.0
        val s = copy(app = id, vfo = f, gain = prefs.getInt(if (id == AppId.FM) "gain" else "gain_$id", id.gain))
        return s.copy(center = centerFor(s, f))
    }

    /** The tuned signal is kept away from the centre, where the dongle has its DC spike. */
    private fun centerFor(s: RadioState, vfo: Double) = when (s.app) {
        AppId.FM -> vfo - s.rate / 4.0
        AppId.TETRA -> vfo - 100e3
        AppId.DMR, AppId.APRS -> vfo + 64e3
        AppId.SONDE, AppId.ISM -> vfo
        AppId.SAT -> vfo - 100e3
        AppId.LORA -> Lora.center(vfo)
        AppId.ANTENNA -> vfo + 200e3
        AppId.ADSB -> 1090e6
        AppId.AIS -> 162e6
        AppId.SWEEP -> 100e6
        AppId.SCANNER -> 446.1e6
    }

    fun startDemo() = start(null)

    /** The permission for [device] must have been granted already. Null = demo, or the recording [file]. */
    /** [fileRate]: of the recording, if it is not the usual one of the application. */
    fun start(device: UsbDevice?, file: String? = null, fileCenter: Double? = null, fileRate: Int? = null) {
        if (_state.value.phase != Phase.IDLE) return
        if (device != null && !Legal.accepted.value) return         // the notice is on the screen
        if (fileCenter != null) _state.update { it.copy(center = fileCenter) }
        _state.update { it.copy(phase = Phase.STARTING, demo = device == null, fileRate = fileRate, message = R.string.starting, error = null) }
        // From the UI thread: Android only lets an app in the foreground start this service.
        ContextCompat.startForegroundService(app, Intent(app, RadioService::class.java))
        scope.launch {
            var fd = -1
            if (device != null) {
                connection = runCatching { app.getSystemService(UsbManager::class.java).openDevice(device) }.getOrNull()
                fd = connection?.fileDescriptor ?: return@launch halt(R.string.open_failed)
            }
            val hackrf = device != null && isHackrf(device)
            _state.update { old ->              // perhaps it was left where only the other kind of receiver goes
                val s = old.copy(lowest = if (hackrf) 1e6 else 500e3, highest = if (hackrf) 6000e6 else 1766e6)
                val vfo = s.vfo.coerceIn(s.lowest, s.highest)
                if (s.app.frequency == null || vfo == s.vfo) s else s.copy(vfo = vfo, center = centerFor(s, vfo))
            }
            Feeds.fitRange()
            prepare()
            val s = _state.value
            val error = Native.start(s.app.ordinal, fd, hackrf, file, s.center, s.rate, s.gain, s.ppm, s.bias)
            if (error != null) return@launch halt(R.string.open_failed, error)
            focused = AudioManager.AUDIOFOCUS_GAIN
            audio.requestAudioFocus(focus)
            volume()
            _state.update { it.copy(phase = Phase.RUNNING, name = Native.sourceName(), gains = Native.gains().toList()) }
        }
    }

    /** Goes to another application, without closing the dongle. [hz] and [mode]: what to tune there. */
    fun open(id: AppId, hz: Double? = null, mode: Mode? = null) {
        if (id == _state.value.app) {
            if (mode != null) setMode(mode)
            if (hz != null) tune(hz)
            return
        }
        prefs.edit { putInt("app", id.ordinal) }
        Rewind.live()
        scope.launch {
            if (_state.value.phase == Phase.RUNNING && _state.value.demo && !id.demo) halt(R.string.no_demo)
            if (_state.value.phase == Phase.RUNNING) {
                Native.halt()                   // or it would take the settings of the new one
                takeMessages()                  // the recording it has just closed
                Feeds.stopped()
            }
            _state.update { old ->
                var s = old.inApp(id)
                if (mode != null) s = s.copy(mode = mode, bandwidth = mode.bandwidths[0])
                if (hz != null) s = s.copy(vfo = hz, center = centerFor(s, hz))
                s
            }
            volume()
            save()
            if (_state.value.phase != Phase.RUNNING) return@launch
            prepare()
            val s = _state.value
            Native.setGain(s.gain)
            Native.launch(s.app.ordinal, s.center, s.rate)?.let { halt(R.string.lost, it) }
        }
    }

    /** The same application again, because now it needs another sample rate. */
    fun relaunch() {
        _state.update { it.copy(center = centerFor(it, it.vfo)) }
        scope.launch {
            if (_state.value.phase != Phase.RUNNING) return@launch
            Native.halt()
            takeMessages()
            prepare()
            val s = _state.value
            Native.launch(s.app.ordinal, s.center, s.rate)?.let { halt(R.string.lost, it) }
        }
    }

    /** What the application must know before it runs. */
    private fun prepare() {
        Native.forget()
        applyDemod()
        Feeds.settings(_state.value.app).forEach { (k, v) -> Native.set(k, v) }
    }

    fun stop() {
        Rewind.live()
        scope.launch { if (_state.value.phase != Phase.IDLE) halt(R.string.idle) }
    }

    fun fail(@StringRes message: Int) {
        if (_state.value.phase == Phase.IDLE) _state.update { it.copy(message = message, error = null) }
    }

    private fun halt(@StringRes message: Int, error: String? = null) {
        Native.stop()                           // before closing the connection it uses
        takeMessages()
        connection?.close()
        connection = null
        audio.abandonAudioFocusRequest(focus)
        _state.update { it.copy(phase = Phase.IDLE, name = "", gains = emptyList(), message = message, error = error, bias = false) }
        Feeds.stopped()
    }

    /** Tunes the application, and the dongle too if the signal is not well inside the captured band. */
    fun tune(hz: Double) {
        val vfo = _state.value.run { hz.coerceIn(lowest, highest) }
        val past = Rewind.state.value.center
        if (past != null && _state.value.run { abs(vfo - past) + width / 2 < rate * 0.45 }) return hear(vfo)
        Rewind.live()
        _state.update {
            val inside = !it.app.whole && abs(vfo - it.center) + it.width / 2 < it.rate * 0.45
            it.copy(vfo = vfo, center = if (inside) it.center else centerFor(it, vfo))
        }
        changed(retune = true)
    }

    /** Something inside the recorded band, while the past is heard: the dongle stays where it is. */
    fun hear(vfo: Double, mode: Mode = _state.value.mode, bandwidth: Int = if (mode == _state.value.mode) _state.value.bandwidth else mode.bandwidths[0]) {
        _state.update { it.copy(vfo = vfo, mode = mode, bandwidth = bandwidth) }
        changed()
    }

    /** Back to the usual place of the captured band. */
    fun recenter() {
        _state.update { it.copy(center = centerFor(it, it.vfo)) }
        changed(retune = true)
    }

    /** Moves the captured band; the tuned signal stays, or is pushed by the edge. */
    fun pan(center: Double) {
        _state.update {
            val c = center.coerceIn(it.lowest, it.highest)
            val reach = it.rate * 0.45 - it.width / 2
            it.copy(center = c, vfo = if (it.app.whole) c else it.vfo.coerceIn(c - reach, c + reach))
        }
        changed(retune = true)
    }

    fun setMode(mode: Mode) {
        _state.update { it.copy(mode = mode, bandwidth = mode.bandwidths[0], stepChoice = 0) }
        changed()
    }

    fun setBandwidth(hz: Int) { _state.update { it.copy(bandwidth = hz) }; changed() }
    fun setSquelch(db: Int?) { _state.update { it.copy(squelch = db) }; changed() }
    fun setStep(hz: Int) { _state.update { it.copy(stepChoice = hz) } }
    fun setDeemphasis(us: Int) { _state.update { it.copy(deemphasis = us) }; changed() }

    fun setGain(tenths: Int) {
        _state.update { it.copy(gain = tenths) }
        hardware { Native.setGain(_state.value.gain) }
    }

    fun setPpm(ppm: Int) {
        _state.update { it.copy(ppm = ppm.coerceIn(-200, 200)) }
        hardware { Native.setPpm(_state.value.ppm) }
    }

    fun setBias(on: Boolean) {
        _state.update { it.copy(bias = on) }
        hardware { Native.setBias(_state.value.bias) }
    }

    private fun hardware(block: () -> Unit) {
        scope.launch { if (_state.value.phase == Phase.RUNNING) block() }
        save()
    }

    private fun changed(retune: Boolean = false) {
        applyDemod()
        if (retune) retunes.trySend(Unit)
        save()
    }

    private fun applyDemod() = _state.value.run {
        Native.setDeemphasis(deemphasis.toDouble())
        if (app == AppId.FM) Native.setDemod(mode.ordinal, vfo, bandwidth.toDouble(), squelch != null, (squelch ?: 0).toDouble())
        else if (app.frequency != null) Native.set("channel_hz", String.format(Locale.US, "%.0f", vfo))
    }

    private fun save() = _state.value.run {
        prefs.edit {
            if (app.frequency != null) putLong(if (app == AppId.FM) "vfo" else "vfo_$app", vfo.toLong())
            putInt(if (app == AppId.FM) "gain" else "gain_$app", gain)
            putInt("mode", mode.ordinal); putInt("bandwidth", bandwidth); putInt("ppm", ppm); putInt("squelch", squelch ?: 0); putInt("deemphasis", deemphasis)
        }
    }
}
