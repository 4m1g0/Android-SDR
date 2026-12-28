package org.androidsdr.app

import android.util.Log
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONObject
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.io.File

/**
 * The decoders on the processor of the phone, with the synthetic recordings of `build/demo` copied into the folder `files` of the application (README).
 * Needs neither the screen nor a receiver.
 */
class DecodersTest {
    private val files = InstrumentationRegistry.getInstrumentation().targetContext.filesDir

    private fun run(app: AppId, name: String, center: Double, seconds: Int, vararg settings: Pair<String, String>): List<JSONObject> {
        val file = File(files, "$name.cu8")
        assumeTrue("$file is missing", file.exists())
        Native.stop()
        Native.forget()
        for ((k, v) in settings) Native.set(k, v)
        assertNull(Native.start(app.ordinal, -1, false, file.path, center, app.rate, -1, 0, false))
        val got = ArrayList<JSONObject>()
        val s = DoubleArray(8)
        var load = 0.0
        repeat(seconds * 10) {
            Thread.sleep(100)
            while (true) got.add(JSONObject(String(Native.nextMessage() ?: break)))
            Native.status(s)
            load = maxOf(load, s[5])
        }
        Native.stop()
        Log.i("sdr-test", "DECODER $name: load up to %.3f, %.0f lost, %s".format(load, s[6], got.groupingBy { it.optString("type") }.eachCount()))
        assertTrue("load $load", load < 0.8)
        return got
    }

    private fun List<JSONObject>.of(type: String) = filter { it.optString("type") == type }

    @Test fun aprs() {
        val m = run(AppId.APRS, "aprs", 144.864e6, 15, "channel_hz" to "144800000")
        assertTrue(m.of("packet").size >= 6)
        assertTrue(m.of("stations").last().getJSONArray("list").length() >= 4)
    }

    @Test fun sondes() {
        val list = run(AppId.SONDE, "sonde", 403e6, 12, "auto" to "1").of("sondes").last().getJSONArray("list").objects()
        assertTrue("$list", list.map { it.getString("type") }.toSet().size >= 4)
    }

    @Test fun sensors() {
        val m = run(AppId.ISM, "ism", 433.92e6, 13).of("device")
        assertTrue("${m.size}", m.map { it.getString("key") }.toSet().size >= 7)
    }

    /** Nobody says that there is LR-FHSS, nor where. */
    @Test fun hopping() {
        val got = run(AppId.LORA, "lora", 868.3e6, 10, "channel_hz" to "868300000").of("packet").filter { it.optString("modulation") == "lrfhss" && it.optBoolean("crc_ok") }
        assertTrue("$got", got.size >= 2 && got.all { it.getDouble("freq_hz") == 867.9e6 })
        val hops = Lora.query("fhss_waves", "id=${got.last().getLong("id")}").json.getJSONArray("hops")
        assertTrue(hops.length() == got.last().getJSONArray("hops").length())
    }

    @Test fun lora() = assertTrue(run(AppId.LORA, "lora", 868.3e6, 10, "bw" to "125000", "plan" to "EU868").of("packet").count { it.optBoolean("crc_ok") } >= 3)

    @Test fun meteor() {
        val m = run(AppId.SAT, "lrpt", 137.8e6, 9, "channel_hz" to "137900000", "mode" to "lrpt")
        assertTrue(m.of("rows").isNotEmpty())
        assertTrue(m.of("state").last().getInt("frames_ok") > 50)
    }

    @Test fun noaa() = assertTrue(run(AppId.SAT, "apt", 137.52e6, 9, "channel_hz" to "137620000", "mode" to "apt").of("rows").isNotEmpty())
    @Test fun sstv() = assertTrue(run(AppId.SAT, "sstv", 145.7e6, 9, "channel_hz" to "145800000", "mode" to "sstv").of("rows").isNotEmpty())
}
