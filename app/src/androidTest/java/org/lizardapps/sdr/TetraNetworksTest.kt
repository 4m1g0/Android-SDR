package org.lizardapps.sdr

import android.content.Context
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The encryption algorithm of a network is remembered, in preferences of the test. */
class TetraNetworksTest {
    private val context = InstrumentationRegistry.getInstrumentation().targetContext
    private val prefs = context.getSharedPreferences("test_networks", Context.MODE_PRIVATE)
    private fun state(mnc: Int = 9, mode: String = "TMO", ksg: Int? = null, time: Double? = null) = JSONObject().put("type", "state").put("mode", mode).put("mcc", 214).put("mnc", mnc)
        .put("ksg", ksg ?: JSONObject.NULL).put("algorithm", ksg?.let { "TEA${it + 1}" } ?: JSONObject.NULL).put("ksg_time", time ?: JSONObject.NULL).put("security_class", JSONObject.NULL)
        .also { TetraNetworks.recall(it, prefs) }

    @After fun clean() { context.deleteSharedPreferences("test_networks") }

    @Test fun eachNetworkHasItsOwn() {
        assertTrue(state().isNull("ksg"))
        state(mode = "DMO", ksg = 2, time = 1000.0)
        assertTrue(prefs.all.isEmpty())
        state(ksg = 1, time = 1000.0)
        assertEquals("TEA2", state().getString("algorithm"))
        assertEquals(1000.0, state().getDouble("ksg_time"), 0.0)
        assertTrue(state(mnc = 8).isNull("ksg"))
        assertTrue(state(mode = "DMO").isNull("ksg"))
        state(ksg = 1, time = 1500.0)                                 // not written all the time
        assertEquals(1000.0, state().getDouble("ksg_time"), 0.0)
        state(ksg = 4, time = 1600.0)                                 // the network changed it
        assertEquals("TEA5", state().getString("algorithm"))
        assertFalse(state().isNull("ksg"))
    }
}
