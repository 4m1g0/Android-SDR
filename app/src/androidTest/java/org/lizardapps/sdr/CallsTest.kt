package org.lizardapps.sdr

import android.util.Log
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.io.File

/** The recordings of the TETRA and DMR calls, with the synthetic signals of `build/demo` in the folder `files` of the application (README), and their player. */
class CallsTest {
    private val context = InstrumentationRegistry.getInstrumentation().targetContext
    private val folder = File(context.cacheDir, "calls_test").apply { deleteRecursively(); mkdirs() }

    @After fun clean() {
        onMain { Calls.live() }
        folder.deleteRecursively()
    }

    private fun onMain(what: () -> Unit) = InstrumentationRegistry.getInstrumentation().runOnMainSync(what)

    /** The calls that ended, and the recordings, listening to a [slot] or to another. */
    private fun run(app: AppId, name: String, center: Double, channel: String, slot: String): Pair<List<JSONObject>, List<JSONObject>> {
        val file = File(context.filesDir, "$name.cu8")
        assumeTrue("$file is missing", file.exists())
        Native.stop()
        Native.forget()
        for ((k, v) in listOf("calls_dir" to folder.path, "channel_hz" to channel, "slot" to slot)) Native.set(k, v)
        assertNull(Native.start(app.ordinal, -1, false, file.path, center, app.rate, -1, 0, false))
        val got = ArrayList<JSONObject>()
        val s = DoubleArray(8)
        var load = 0.0
        repeat(140) {
            Thread.sleep(100)
            while (true) got.add(JSONObject(String(Native.nextMessage() ?: break)))
            Native.status(s)
            load = maxOf(load, s[5])
        }
        Native.stop()
        while (true) got.add(JSONObject(String(Native.nextMessage() ?: break)))
        val recordings = got.filter { it.optString("type") == "recording" }
        Log.i("sdr-test", "CALLS $name slot $slot: load up to %.3f, %.0f lost, recordings ${recordings.map { it.getJSONObject("call").run { "S${getInt("slot")} ${optString("dst")}" } + " ${it.get("audio_s")} s" }}".format(load, s[6]))
        assertTrue("load $load", load < 0.8)
        for (r in recordings) assertEquals(44 + r.getDouble("audio_s") * 16_000, File(r.getString("path")).length().toDouble(), 200.0)
        assertTrue(folder.list()!!.none { it.endsWith(".part") })
        return got.filter { it.optString("type") == "call" && it.optString("event") == "end" }.map { it.getJSONObject("call") } to recordings
    }

    @Test fun dmrRecordsBothSlots() {
        val (calls, recordings) = run(AppId.DMR, "dmr", 446.22025e6, "446156250", "1")
        val to = recordings.map { it.getJSONObject("call").run { getInt("slot") to getInt("dst") } }.toSet()
        assertTrue("$to", 1 to 214 in to && 2 to 8 in to)
        assertTrue(calls.any { it.optBoolean("encrypted") && it.getInt("dst") == 77 })
        assertFalse("$to", to.any { it.second == 77 })
    }

    @Test fun tetraRecordsWhatIsNotHeard() {
        TetraCodec.prepare()                                          // the first time it needs the network
        val end = System.currentTimeMillis() + 40_000
        while (TetraCodec.state.value == TetraCodec.State.PREPARING && System.currentTimeMillis() < end) Thread.sleep(50)
        assertEquals(TetraCodec.State.READY, TetraCodec.state.value)
        val (calls, recordings) = run(AppId.TETRA, "tetra", 392.0e6, "392100000", "1")
        assertEquals(setOf(2), recordings.map { it.getJSONObject("call").getInt("slot") }.toSet())
        assertTrue(calls.any { it.getInt("slot") == 3 && it.optBoolean("encrypted") })
    }

    /** Two calls: the second one follows the first, and then it is live again. An encrypted one loses what was recorded of it. */
    @Test fun playsInARow() {
        val now = System.currentTimeMillis() / 1000.0
        fun call(id: Int, t: Double, encrypted: Boolean = false) = JSONObject().put("id", id).put("slot", 1).put("t_start", t).put("duration", 1.0).put("group", true).put("dst", 999_001).put("src", id)
            .put("encrypted", encrypted).put("call_id", 7).put("freq_hz", 1)
        fun wav(name: String) = File(folder, name).apply {
            val data = 16_000
            val h = java.nio.ByteBuffer.allocate(44 + data).order(java.nio.ByteOrder.LITTLE_ENDIAN)
            h.put("RIFF".toByteArray()).putInt(36 + data).put("WAVEfmt ".toByteArray()).putInt(16).putShort(1).putShort(1).putInt(8000).putInt(16_000).putShort(2).putShort(16).put("data".toByteArray()).putInt(data)
            writeBytes(h.array())
        }
        fun mine() = Calls.list(AppId.TETRA).value.filter { it.dst == "999001" }
        fun wait(what: () -> Boolean) {
            val end = System.currentTimeMillis() + 10_000
            while (!what()) { assertTrue("timeout", System.currentTimeMillis() < end); Thread.sleep(20) }
        }
        val before = Calls.filter(AppId.TETRA).value
        Calls.setFilter(AppId.TETRA) { CallFilter(group = "999001") }
        try {
            for (i in 1..2) {
                Calls.message(AppId.TETRA, JSONObject().put("type", "call").put("event", "end").put("call", call(i, now - 20 + 5 * i)), 0)
                Calls.message(AppId.TETRA, JSONObject().put("type", "recording").put("path", wav("$i.wav").path).put("audio_s", 1.0).put("call", call(i, now - 20 + 5 * i)), 0)
            }
            assertEquals(2, mine().size)
            onMain { Calls.seek(AppId.TETRA, mine().last().time + 200) }
            wait { Calls.playback.value?.call?.src == "1" && Calls.playback.value!!.position > 300 }
            wait { Calls.playback.value?.call?.src == "2" }
            wait { Calls.playback.value == null }
            wait { mine().all { it.heard } }
            Calls.message(AppId.TETRA, JSONObject().put("type", "call").put("event", "end").put("call", call(3, now - 2, true)), 0)
            assertTrue(mine().all { it.path == null })
            assertFalse(File(folder, "1.wav").exists() || File(folder, "2.wav").exists())
        } finally {
            mine().forEach(Calls::erase)
            Calls.setFilter(AppId.TETRA) { before }
        }
    }
}
