package org.lizardapps.sdr

import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.view.View
import androidx.annotation.StringRes
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsSelected
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasTestTag
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.test.platform.app.InstrumentationRegistry
import org.lizardapps.sdr.ui.MapView
import org.lizardapps.sdr.ui.orbitLines
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import java.io.File

/** The orbits on the map, without a receiver. Leaves pictures in the folder `screens` of the application. */
class SatellitesTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()
    private val test = InstrumentationRegistry.getInstrumentation()
    private val folder by lazy { File(test.targetContext.filesDir, "screens").apply { mkdirs() } }
    private val meteor = "1 57166U 23091A   26358.15712043 -.00000008  00000+0  15355-4 0  9998\n2 57166  98.5840  48.9900 0003615 354.3991   5.7147 14.24058939181559"
    private val time = 1798135000L                      // of those elements

    private fun track(lat: Double): List<Spot> = JSONObject(String(Native.satTrack(meteor, 57166, lat, -3.7, time - 1200.0, time + 6000.0, 30.0))).getJSONArray("track").let { a ->
        List(a.length()) { i -> a.getJSONArray(i).run { Spot(57166, (getDouble(0) * 1000).toLong(), getDouble(1), getDouble(2), elevation = if (length() == 7) getDouble(4) else -90.0) } }
    }

    @Test fun theOrbitIsDrawn() {
        assertEquals(241, track(40.4).size)
        assertTrue(track(999.0).all { it.elevation == -90.0 })      // without a position there is still a track
        val s = SatState(satellites = listOf(Satellite(57166, "Meteor-M2-3", listOf(137.9e6), 137.9e6, "lrpt", "active", true)), tracks = mapOf(57166 to track(40.4)))
        val (paths, _) = orbitLines(s, time * 1000)
        assertTrue(paths.size >= 2)
        for ((name, w, h) in listOf(Triple("upright", 1080, 900), Triple("lying", 1500, 900))) {
            fun draw(lines: Boolean): Bitmap {
                val b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
                test.runOnMainSync {
                    MapView(test.targetContext).run {
                        globe = true
                        measure(View.MeasureSpec.makeMeasureSpec(w, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(h, View.MeasureSpec.EXACTLY))
                        layout(0, 0, w, h)
                        if (lines) this.paths = paths
                        draw(Canvas(b))
                    }
                }
                return b
            }
            val b = draw(true)
            b.compress(Bitmap.CompressFormat.PNG, 100, File(folder, "orbit_$name.png").outputStream())
            val green = Color.valueOf(paths.last().color or (255 shl 24))
            val columns = (0 until w step 3).count { x -> (0 until h).any { y -> Color.valueOf(b.getPixel(x, y)).run { green() - red() > 0.15f && green() > green.green() * 0.4f } } }
            assertTrue("$name: the orbit is in $columns columns", columns > w / 3 / 3)     // lying down the poles, where it is widest, are out
        }
    }

    private fun text(@StringRes id: Int) = ui.activity.getString(id)
    private fun wait(what: () -> Boolean) = ui.waitUntil(20_000, what)

    /** What is seen on opening the application, upright and lying down. The orbits need the Internet, or to have been downloaded before. */
    @Test fun theMapIsTheFirstThing() {
        for ((name, asked, got) in listOf(Triple("upright", ActivityInfo.SCREEN_ORIENTATION_PORTRAIT, Configuration.ORIENTATION_PORTRAIT),
            Triple("lying", ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE, Configuration.ORIENTATION_LANDSCAPE))) {
            ui.activity.requestedOrientation = asked
            wait { ui.activity.resources.configuration.orientation == got }
            for (a in listOf(AppId.FM, AppId.SAT)) {
                ui.onNodeWithTag("apps").performClick()
                ui.onNode(hasText(text(a.title)) and hasText(a.icon)).performClick()
                wait { Radio.state.value.app == a }
            }
            ui.onNodeWithTag("view0").assertIsSelected()
            ui.onNodeWithTag("main").assertIsDisplayed()
            wait { Satellites.now.value.spots.isNotEmpty() && Satellites.state.value.tracks.values.any { it.size > 100 } }
            picture("SAT_map_$name")
            ui.runOnUiThread { Satellites.choose(Satellites.now.value.spots.first().number) }
            picture("SAT_chosen_$name")
            ui.runOnUiThread { Satellites.choose(null) }
            ui.onAllNodes(hasText(text(R.string.app_sat)) and hasClickAction() and !hasTestTag("apps")).onFirst().performClick()
            picture("SAT_list_$name")
            for (v in listOf(1, 2, 0)) ui.onNodeWithTag("view$v").performClick().assertIsSelected()
        }
        ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
    }

    private fun picture(name: String) {
        Thread.sleep(3000)
        ui.waitForIdle()
        val b = test.uiAutomation.takeScreenshot()
        File(folder, "$name.jpg").outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 80, it) }
    }
}
