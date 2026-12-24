package org.androidsdr.app

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** The past of the maps, with an hour of 100 invented aircraft. */
class HistoryTest {
    private val minute = 60_000L

    @Test fun mapAsItWas() {
        val end = System.currentTimeMillis() + 1_000_000_000L          // apart from anything real
        val start = end - 60 * minute
        val runtime = Runtime.getRuntime()
        val began = System.nanoTime()
        for (s in 0 until 3600) {
            val now = start + s * 1000L
            History.add(AppId.ADSB, List(100) { i ->
                val alt = 1000.0 + s
                Target("t$i", "N$i", 40.0 + s * 0.001, -3.0 + i * 0.01, 90.0, JSONObject("""{"hex":"t$i","alt_baro":$alt,"gs":300,"country":"X"}"""), emptyList())
            }.filter { it.id != "t7" || s < 3000 }, now)
        }
        val perSecond = (System.nanoTime() - began) / 3600 / 1e6
        assertTrue("$perSecond ms", perSecond < 20)
        val (from, to) = History.range(AppId.ADSB)!!
        assertTrue("${(to - from) / minute}", (to - from) / minute in 29..30)      // only the last half hour is kept
        val then = History.map(AppId.ADSB, start + 2900_000L)
        assertEquals(100, then.targets.size)
        val t = then.targets.first { it.id == "t3" }
        assertEquals(42.9, t.lat!!, 0.003)
        assertEquals(3900.0, t.json.getDouble("alt_baro"), 3.0)
        assertEquals("X", t.json.getString("country"))
        assertTrue(t.trail.size in 100..301)
        assertEquals(99, History.map(AppId.ADSB, start + 3200_000L).targets.size)
        System.gc()
        val used = (runtime.totalMemory() - runtime.freeMemory()) / 1e6
        assertTrue("$used MB", used < 120)
        History.live()
        assertNull(History.past.value.at)
    }
}
