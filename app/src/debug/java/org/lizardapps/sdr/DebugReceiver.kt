package org.lizardapps.sdr

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.util.Log

/**
 * Debug builds only: drives the receiver from adb, and logs the status with the tag `sdr-test`.
 * `adb shell am broadcast -n org.lizardapps.sdr/.DebugReceiver --es do demo|stop|tune|pan|mode|squelch|status|app|file|range|slot --es v VALUE`
 * `file`: a .cu8 recording in the files folder of the application, as `NAME,CENTRE_MHZ` or `NAME,CENTRE_MHZ,RATE`
 */
class DebugReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val v = intent.getStringExtra("v").orEmpty()
        when (intent.getStringExtra("do")) {
            "demo" -> Radio.startDemo()
            "stop" -> Radio.stop()
            "tune" -> Radio.tune(v.toDouble() * 1e6)
            "pan" -> Radio.pan(v.toDouble() * 1e6)
            "mode" -> Radio.setMode(Mode.valueOf(v))
            "squelch" -> Radio.setSquelch(v.toIntOrNull())
            "app" -> Radio.open(AppId.valueOf(v))
            "file" -> v.split(",").let { Radio.start(null, context.filesDir.resolve(it[0]).path, it[1].toDouble() * 1e6, it.getOrNull(2)?.toInt()) }
            "range" -> v.split(",").let { Feeds.setRange(it[0].toDouble() * 1e6, it[1].toDouble() * 1e6) }
            "plan" -> Lora.set { it.copy(plan = v) }
            "fhss" -> Lora.set { it.copy(fhss = v != "0") }
            "measure" -> Antennas.measure()
            "sat" -> Satellites.setMode(v)
            "slot" -> Feeds.setSlot(Radio.state.value.app, v)
        }
        val s = DoubleArray(8).also(Native::status)
        Radio.state.value.run {
            Log.i("sdr-test", "$app $phase vfo=${vfo / 1e6} center=${center / 1e6} $mode running=${s[0]} lost=${s[1]} stereo=${s[2]} open=${s[3]} " +
                "level=%.1f load=%.3f dropped=%.0f gaps=%.0f".format(s[4], s[5], s[6], s[7]))
        }
        for (a in listOf(AppId.ADSB, AppId.AIS, AppId.APRS, AppId.SONDE)) Feeds.map(a).value.run { if (targets.isNotEmpty()) Log.i("sdr-test", "$a ${targets.size} $stats") }
        for (a in listOf(AppId.TETRA, AppId.DMR)) Feeds.voice(a).value.run { if (status != null) Log.i("sdr-test", "$a ${events.size} events, last ${events.take(3)} $status") }
        Lora.state.value.run { if (status != null) Log.i("sdr-test", "LORA ${packets.size} packets, last ${packets.take(3)}, LR-FHSS ${packets.filter { it.hopping }.take(3)} $status") }
        Antennas.level.value?.let { Log.i("sdr-test", "LEVEL $it ${Antennas.state.value.measured}") }
        Feeds.ism.value.run { if (status != null) Log.i("sdr-test", "ISM ${devices.map { it.title }} $status") }
        Satellites.state.value.run { Log.i("sdr-test", "SAT $mode ${passes.size} passes, live ${live?.rows}, ${images.size} images $status") }
        Feeds.sweep.value.run { if (signals.isNotEmpty()) Log.i("sdr-test", "SWEEP $seconds s: " + signals.joinToString { "%.4f".format(it.freq / 1e6) }) }
        Feeds.scan.value.run { Log.i("sdr-test", "SCAN $channels channels, $speed/s, hit=$hit, ${log.size} recordings, last ${log.firstOrNull()}") }
    }
}
