package org.lizardapps.sdr

import android.content.ContentUris
import android.content.Context
import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Bitmap
import android.net.Uri
import android.provider.MediaStore
import androidx.annotation.StringRes
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsOff
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasTestTag
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onLast
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTouchInput
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import java.io.File
import java.time.Instant
import kotlin.math.max

/**
 * The sonde map, the page of a flight, the downloads and SondeHub, with invented flights over Madrid. The log works on a database of its own and
 * SondeHub on a network of its own: nothing of the user is touched and nothing leaves the phone. Leaves pictures in the folder `screens`.
 */
class SondeScreenTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()
    private val context get() = InstrumentationRegistry.getInstrumentation().targetContext
    private val folder by lazy { File(context.filesDir, "screens").apply { mkdirs() } }

    private fun text(@StringRes id: Int, vararg a: Any) = ui.activity.getString(id, *a)
    private fun there(t: String) = ui.onAllNodes(hasText(t, substring = true)).fetchSemanticsNodes(atLeastOneRootRequired = false).isNotEmpty()
    private fun wait(what: () -> Boolean) = ui.waitUntil(15_000, what)
    /** The one on top: dialogs come after the screen. */
    private fun click(t: String) = ui.onAllNodes(hasText(t) and hasClickAction()).onLast().performClick()
    private fun see(t: String) = assertTrue(t, there(t))

    private fun picture(name: String) {
        ui.waitForIdle()
        Thread.sleep(1500)
        val b = InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot()
        File(folder, "$name.jpg").outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 80, it) }
    }

    private fun turn(orientation: Int, expected: Int) {
        ui.activity.requestedOrientation = orientation
        wait { ui.activity.resources.configuration.orientation == expected }
        Thread.sleep(800)
    }

    /** Up to 30 km in 5 m/s and down again, a reading each 5 s, five minutes of silence on the way up, pressure only above 10 km and never speed. */
    private fun flight(start: Double): List<JSONObject> {
        val out = ArrayList<JSONObject>()
        var alt = 650.0
        var rising = true
        var i = 0
        while (rising || alt > 700) {
            val climb = if (rising) 5.0 else -max(5.0, alt / 1200)
            alt += climb * 5
            if (alt >= 30_000) rising = false
            i++
            if (i in 400..460) continue
            val s = JSONObject().put("serial", "TEST0002").put("type", "RS41").put("t", start + i * 5).put("frame", i).put("lat", 40.4168 + i * 0.0002).put("lon", -3.7038 + i * 0.0004)
                .put("alt_m", alt).put("climb", climb).put("temp", if (alt < 12_000) 18 - alt * 0.0065 else -60 + (alt - 12_000) * 0.001).put("humidity", max(3.0, 70 - alt / 250))
            if (alt > 10_000) s.put("pressure", 1013.25 * Math.exp(-alt / 7400))
            out.add(s)
        }
        return out
    }

    /** The file that the application left in Downloads, read and then removed: it was made by this test. */
    private fun downloaded(name: String): ByteArray {
        val r = context.contentResolver
        val found = ArrayList<Uri>()
        r.query(MediaStore.Downloads.EXTERNAL_CONTENT_URI, arrayOf(MediaStore.MediaColumns._ID), MediaStore.MediaColumns.DISPLAY_NAME + " = ?", arrayOf(name), null)!!.use {
            while (it.moveToNext()) found.add(ContentUris.withAppendedId(MediaStore.Downloads.EXTERNAL_CONTENT_URI, it.getLong(0)))
        }
        assertEquals(name, 1, found.size)
        return r.openInputStream(found[0])!!.use { it.readBytes() }.also { r.delete(found[0], null, null) }
    }

    @Test fun sondeScreens() {
        val prefs = context.getSharedPreferences("feeds", Context.MODE_PRIVATE)
        val home = prefs.getString("home", null)
        val app = Radio.state.value.app
        val hub = SondeHub.state.value.settings
        val http = SondeHub.http
        val place = SondeHub.home
        val now = System.currentTimeMillis() / 1000.0
        val start = now - 3 * 3600
        SondeHub.http = { method, url, _, _ ->
            val other = JSONObject().put("serial", "TEST0003").put("type", "RS41").put("lat", 40.52).put("lon", -3.55).put("alt", 12_300).put("vel_v", -14.2).put("vel_h", 9.0)
                .put("datetime", Instant.now().toString()).put("uploader_callsign", "TEST-STATION").put("frame", 10)
            if (method != "GET") HubReply(200, "")
            else if ("/sonde/TEST0003" in url) HubReply(200, JSONArray(List(120) { i ->
                JSONObject(other.toString()).put("datetime", Instant.now().minusSeconds(1200L - i * 10).toString()).put("alt", 6000 + i * 60).put("frame", i).put("temp", -20 - i * 0.2)
            }).toString())
            else HubReply(200, JSONObject().put("TEST0003", other).toString())
        }
        try {
            context.deleteDatabase("test_sondes.db")
            SondeLog.use("test_sondes.db")
            SondeHub.home = { 40.4168 to -3.7038 }
            SondeHub.set { HubSettings() }
            SondeHub.reset()
            ui.runOnUiThread { Feeds.setHome(40.4168, -3.7038); Radio.open(AppId.SONDE) }
            // Without a receiver the card of the first steps covers the list; hiding it is not remembered.
            wait { there(text(R.string.flights)) }
            if (there(text(R.string.home_hide))) click(text(R.string.home_hide))
            val readings = flight(start)
            for (s in readings) SondeLog.received(listOf(s), demo = true)
            wait { SondeLog.flights.value.any { it.serial == "TEST0002" && it.samples == readings.size } }

            // A sonde on the map: each value with its name and unit, and the list still there.
            val heard = JSONObject().put("serial", "TEST0004").put("type", "RS41").put("subtype", "RS41-SG").put("freq_hz", 403_000_000).put("lat", 40.46).put("lon", -3.65)
                .put("alt_m", 8450).put("climb", 5.2).put("speed", 12.0).put("heading", 70).put("temp", -35.5).put("humidity", 40).put("phase", "ascent").put("sats", 9)
                .put("battery", 2.8).put("t", now).put("distance_km", 6.6).put("bearing", 40).put("elevation", 51.0).put("snr_db", 22).put("age", 1).put("frames", 321)
                .put("landing", JSONObject().put("lat", 40.55).put("lon", -3.4).put("alt_m", 650).put("t", now + 3000).put("in_s", 3000).put("if_now", true).put("measured", false))
            ui.runOnUiThread { Feeds.message(AppId.SONDE, JSONObject().put("list", JSONArray().put(heard))) }
            wait { there("↑ 5.2 m/s") }
            ui.onAllNodes(hasText("TEST0004") and hasClickAction()).onFirst().performClick()
            for (id in listOf(R.string.det_altitude, R.string.det_climb, R.string.det_elevation, R.string.det_landing_now)) see(text(id) + " ⓘ")
            see("8450 m")
            see("12.0 m/s (43 km/h)")
            // Not only there: the first values are on the screen, without scrolling.
            for (id in listOf(R.string.det_phase, R.string.det_altitude, R.string.det_climb)) ui.onNode(hasText(text(id) + " ⓘ")).assertIsDisplayed()
            picture("sonde_details")
            ui.onNode(hasText(text(R.string.det_elevation) + " ⓘ")).performScrollTo().performClick()
            see(text(R.string.det_elevation_help))
            click(text(R.string.accept))
            turn(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE, Configuration.ORIENTATION_LANDSCAPE)
            picture("sonde_details_lying")
            assertTrue(ui.onAllNodes(hasText("TEST0004") and hasClickAction()).fetchSemanticsNodes().isNotEmpty())
            turn(ActivityInfo.SCREEN_ORIENTATION_PORTRAIT, Configuration.ORIENTATION_PORTRAIT)
            click(text(R.string.close))

            // The page of the flight.
            click(text(R.string.flights))
            see(text(R.string.flight_demo))
            picture("sonde_flights")
            ui.onAllNodes(hasText("TEST0002", substring = true) and hasClickAction()).onFirst().performClick()
            wait { ui.onAllNodes(hasTestTag("graph_PRESSURE")).fetchSemanticsNodes(atLeastOneRootRequired = false).isNotEmpty() }
            for ((id, unit) in listOf(R.string.det_altitude to "m", R.string.det_temperature to "°C", R.string.det_humidity to "%", R.string.det_pressure to "hPa", R.string.det_climb to "m/s"))
                see(text(id) + " (" + unit + ")")
            see(text(R.string.no_speed))
            see(text(R.string.touch_graph))
            ui.onNodeWithTag("graph_ALTITUDE").performTouchInput { down(center); up() }
            wait { !there(text(R.string.touch_graph)) }
            see(" °C")
            picture("sonde_page")
            turn(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE, Configuration.ORIENTATION_LANDSCAPE)
            picture("sonde_page_lying")
            turn(ActivityInfo.SCREEN_ORIENTATION_PORTRAIT, Configuration.ORIENTATION_PORTRAIT)
            click(text(R.string.against_altitude))
            wait { there(text(R.string.against_altitude_title, text(R.string.det_temperature) + " (°C)")) }
            ui.onNodeWithTag("graph_TEMPERATURE").performScrollTo().performTouchInput { down(center); up() }
            picture("sonde_by_altitude")

            // Taking it out: the table and the picture, to the Downloads folder.
            click(text(R.string.download))
            picture("sonde_download")
            val stamp = java.text.SimpleDateFormat("yyyyMMdd-HHmm", java.util.Locale.US).format(java.util.Date((readings[0].getDouble("t") * 1000).toLong()))
            click(text(R.string.save_downloads))
            wait { there("sonde_TEST0002_$stamp.csv") }
            assertEquals(readings.size + 1, String(downloaded("sonde_TEST0002_$stamp.csv")).trim().lines().size)
            ui.onNode(hasText(text(R.string.file_png)) and hasClickAction()).performScrollTo().performClick()
            ui.onNode(hasText(text(R.string.save_downloads)) and hasClickAction()).performScrollTo().performClick()
            wait { there("sonde_TEST0002_$stamp.png") }
            File(folder, "sonde_graphs.png").writeBytes(downloaded("sonde_TEST0002_$stamp.png"))
            click(text(R.string.close))
            click(text(R.string.close))         // the page
            click(text(R.string.close))         // the list

            // SondeHub: everything off; once on, what others receive is there and told apart.
            click(text(R.string.hub_button))
            for (tag in listOf("hubShow", "hubUpload", "hubPosition")) ui.onNodeWithTag(tag).assertIsOff()
            see(text(R.string.hub_admit))
            picture("sonde_hub")
            ui.onNodeWithTag("hubShow").performClick()
            wait { SondeHub.state.value.targets.any { it.id == "TEST0003" } }
            click(text(R.string.close))
            wait { there("SondeHub · TEST-STATION") }
            ui.onAllNodes(hasText("TEST0003", substring = true) and hasClickAction()).onFirst().performClick()
            see(text(R.string.det_received_by))
            picture("sonde_hub_map")
            click(text(R.string.hub_flight))
            wait { there(text(R.string.flight_hub)) }
            picture("sonde_hub_flight")
            click(text(R.string.close))

            click(text(R.string.close))         // the selected sonde: the buttons of the map come back

            // Deleting asks first.
            click(text(R.string.flights))
            val flights = SondeLog.flights.value.size
            ui.onAllNodes(hasText(text(R.string.delete_flight)) and hasClickAction()).onFirst().performClick()
            see(text(R.string.cancel))
            assertEquals(flights, SondeLog.flights.value.size)
            click(text(R.string.delete_flight))
            wait { SondeLog.flights.value.size == flights - 1 }
        } finally {
            ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
            SondeHub.set { HubSettings() }
            SondeHub.reset()
            SondeLog.use(null)
            context.deleteDatabase("test_sondes.db")
            SondeHub.http = http
            SondeHub.home = place
            SondeHub.set { hub }
            prefs.edit().apply { if (home == null) remove("home") else putString("home", home) }.commit()
            ui.runOnUiThread { Radio.open(app) }
        }
    }
}
