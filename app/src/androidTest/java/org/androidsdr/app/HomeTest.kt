package org.androidsdr.app

import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Bitmap
import android.util.Log
import androidx.annotation.StringRes
import androidx.compose.ui.test.assertCountEquals
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasScrollToNodeAction
import androidx.compose.ui.test.hasTestTag
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithTag
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performScrollToNode
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import java.io.File
import java.util.Locale

/** The menu, the first steps, the settings and pictures of the screens, in Spanish. Everything is left as it was found. */
class HomeTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()
    private val test = InstrumentationRegistry.getInstrumentation()
    private val folder by lazy { File(test.targetContext.filesDir, "screens").apply { mkdirs() } }
    private var language = ""
    private lateinit var app: AppId

    private fun text(@StringRes id: Int, vararg a: Any) = ui.activity.getString(id, *a)
    private fun wait(what: () -> Boolean) = ui.waitUntil(20_000, what)
    private fun click(t: String) = ui.onAllNodes(hasText(t) and hasClickAction() and !hasTestTag("apps")).onFirst().performClick()

    @Before fun spanish() {
        language = Language.of(ui.activity)
        app = Radio.state.value.app
        ui.runOnUiThread { Language.set(ui.activity, "es") }
        wait { Language.of(ui.activity) == "es" && ui.onAllNodes(hasTestTag("apps")).fetchSemanticsNodes(atLeastOneRootRequired = false).isNotEmpty() }
    }

    @After fun restore() {
        Radio.stop()
        wait { Radio.state.value.phase == Phase.IDLE }
        ui.runOnUiThread {
            ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
            Radio.open(app)
            Language.set(ui.activity, language)
        }
        wait { Language.of(ui.activity) == language }
    }

    private fun turn(lying: Boolean) {
        ui.activity.requestedOrientation = if (lying) ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE else ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        wait { ui.activity.resources.configuration.orientation == if (lying) Configuration.ORIENTATION_LANDSCAPE else Configuration.ORIENTATION_PORTRAIT }
    }

    private fun open(a: AppId) {
        ui.onNodeWithTag("apps").performClick()
        ui.onNode(hasText(text(a.title)) and hasText(a.icon)).performClick()
        wait { Radio.state.value.app == a }
    }

    /** The clock of the screen stands still while a test sleeps: this lets the views that ask again and again go on. */
    private fun live(ms: Long) = repeat((ms / 100).toInt()) { Thread.sleep(100); ui.mainClock.advanceTimeBy(100) }

    private fun picture(name: String, pause: Long = 1200) {
        ui.waitForIdle()
        Thread.sleep(pause)
        ui.waitForIdle()
        val b = test.uiAutomation.takeScreenshot()
        File(folder, "home_$name.jpg").outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 80, it) }
    }

    @Test fun menuCardAndSettings() {
        for (lying in listOf(false, true)) {
            val at = if (lying) "lying" else "upright"
            turn(lying)
            open(AppId.FM)
            ui.onNodeWithTag("apps").performClick()
            for (a in AppId.entries) ui.onNode(hasText(text(a.title)) and hasText(a.icon)).assertIsDisplayed()      // all at once, without sliding
            picture("menu_$at")
            ui.onNode(hasText(text(AppId.FM.title)) and hasText(AppId.FM.icon)).performClick()
            ui.onNodeWithText(text(R.string.home_start)).assertIsDisplayed()
            if (lying) click(text(R.string.home_start))                            // lying down it starts folded
            ui.onNodeWithText(text(R.string.home_try_demo)).assertExists()
            picture("card_$at")
            click(text(R.string.settings))
            ui.onNodeWithText(text(R.string.home_this_app)).assertIsDisplayed()
            picture("settings_$at")
            ui.onNodeWithText(text(R.string.home_phone)).performScrollTo().assertIsDisplayed()
            ui.runOnUiThread { ui.activity.onBackPressedDispatcher.onBackPressed() }
            ui.onNodeWithText(text(R.string.home_this_app)).assertDoesNotExist()
            click(text(R.string.settings))
            click(text(R.string.close))
            ui.onNodeWithText(text(R.string.home_this_app)).assertDoesNotExist()
        }
        turn(false)
        click(text(R.string.home_start))                                            // folded to one line
        ui.onNodeWithText(text(R.string.home_try_demo)).assertDoesNotExist()
        ui.runOnUiThread { Radio.fail(R.string.no_dongle) }
        ui.onNodeWithText(text(R.string.no_dongle)).assertIsDisplayed()        // what goes wrong is said although the card is folded
        picture("card_error")
        click(text(R.string.no_dongle))
        click(text(R.string.home_try_demo))
        wait { Radio.state.value.phase == Phase.RUNNING }
        ui.onNodeWithText(text(R.string.home_try_demo)).assertDoesNotExist()
        picture("fm_running", 2500)
        click(text(R.string.settings))
        picture("settings_running")
        ui.onNodeWithText(text(R.string.legal_title)).performScrollTo().performClick()         // the notice can be read again
        picture("legal_again")
        click(text(R.string.accept))
    }

    /** With the receiver stopped the first steps have their own room: nothing of the application is under them. */
    @Test fun theCardCoversNothing() {
        for (lying in listOf(false, true)) {
            turn(lying)
            for (a in listOf(AppId.APRS, AppId.SONDE, AppId.ISM, AppId.SCANNER)) {
                open(a)
                fun check() {
                    val card = ui.onNodeWithTag("start").fetchSemanticsNode().boundsInRoot
                    val content = ui.onNodeWithTag("content").fetchSemanticsNode().boundsInRoot
                    assertTrue("$a: $card over $content", card.top >= content.bottom - 1)
                }
                check()
                picture("stopped_${a.name}_${if (lying) "lying" else "upright"}", 800)
                if (a == AppId.APRS) {
                    ui.onNodeWithTag("isButton").performClick()                 // a real touch at its centre
                    ui.onNodeWithTag("isDialog").assertExists()
                    click(text(R.string.close))
                }
                click(text(R.string.home_start))                               // the other way, folded or not
                check()
                click(text(R.string.home_start))
            }
        }
    }

    @Test fun analyzerAndAntennas() {
        turn(false)
        val range = Feeds.sweep.value
        val design = Antennas.state.value.design
        try {
            open(AppId.SWEEP)
            click(text(R.string.demo))
            ui.runOnUiThread { Feeds.setRange(88e6, 108e6) }
            wait { Feeds.sweep.value.signals.size >= 10 }
            picture("sweep", 3000)
            ui.onAllNodes(hasText(text(R.string.sig_broadcast)) and hasClickAction()).onFirst().performClick()
            picture("sweep_signal")
            click(text(R.string.close))
            Radio.stop()
            wait { Radio.state.value.phase == Phase.IDLE }

            open(AppId.ANTENNA)
            click(text(R.string.designer))
            wait { ui.onAllNodes(hasText(text(R.string.ant_want))).fetchSemanticsNodes().isNotEmpty() }
            click(text(R.string.ant_want_satellites))
            ui.onNodeWithText(text(R.string.ant_length, "52")).assertIsDisplayed()
            picture("antenna", 2500)
            turn(true)
            picture("antenna_lying", 2500)
        } finally {
            ui.runOnUiThread { Feeds.setRange(range.start, range.stop); Antennas.setDesign(design) }
        }
    }

    /** All the channels of the plan at once: the marks, a box for each one, the table, and going from packet to packet. */
    @Test fun loraInAllItsChannels() {
        val recording = File(test.targetContext.filesDir, "lora_plan.cu8")
        assumeTrue("make_demo_lora.py plan, and copied to the application", recording.exists())
        turn(false)
        open(AppId.LORA)
        val mine = Lora.state.value
        val vfo = Radio.state.value.vfo
        try {
            ui.runOnUiThread { Lora.set { LoraState() } }
            click(text(R.string.lora_all_channels))
            assertEquals("EU868", Lora.state.value.plan)
            picture("plan_idle")
            ui.runOnUiThread { Radio.start(null, recording.path, 867.8e6, 1_920_000) }
            wait { Lora.state.value.packets.size >= 4 }
            ui.onAllNodesWithTag("channel").assertCountEquals(8)
            picture("plan_early", 200)
            wait { Lora.state.value.packets.let { p -> p.any { it.hopping } && p.map { it.freq }.distinct().size >= 5 } }
            picture("plan", 200)
            ui.onAllNodesWithTag("channel")[4].performClick()
            live(4000)
            picture("plan_channel", 0)
            click(text(R.string.lora_look_chirps))
            live(3000)
            picture("plan_chirps", 0)
            ui.onAllNodes(hasTestTag("packet") or hasTestTag("hopped")).onFirst().performClick()
            picture("plan_packet", 1500)
            val shown = Lora.state.value.packets.size
            click("◀")
            picture("plan_older")
            assertTrue(shown >= 4)
            ui.runOnUiThread { ui.activity.onBackPressedDispatcher.onBackPressed() }
            click(text(R.string.lora_look_spectrum))
            turn(true)
            picture("plan_lying", 2500)
            val load = DoubleArray(8).also(Native::status)
            Log.i("sdr-test", "8 channels of LoRa: ${load.joinToString(" ") { "%.3f".format(Locale.US, it) }}")
        } finally {
            Radio.stop()
            wait { Radio.state.value.phase == Phase.IDLE }
            ui.runOnUiThread { Lora.set { mine.copy(status = null, packets = emptyList(), recorded = null) }; Radio.tune(vfo) }
        }
    }

    @Test fun satellitesAndLora() {
        val mine = Lora.state.value
        var vfo: Double? = null                             // of LoRa: each application has its own
        val prefs = test.targetContext.getSharedPreferences("ui", 0)
        val folded = listOf("more_sat", "more_lora").associateWith { prefs.getBoolean(it, false) }
        prefs.edit().putBoolean("more_sat", false).putBoolean("more_lora", false).commit()
        try {
            turn(false)
            open(AppId.SAT)
            picture("sat_map", 2500)
            click(text(R.string.app_sat))
            picture("sat_list")
            val more = text(R.string.home_more) + " ▾"
            ui.onNode(hasScrollToNodeAction()).performScrollToNode(hasText(more))
            picture("sat_folded")
            click(more)
            picture("sat_more")
            turn(true)
            picture("sat_lying", 2500)

            turn(false)
            open(AppId.LORA)
            vfo = Radio.state.value.vfo
            ui.runOnUiThread { Lora.set { LoraState() }; Radio.tune(868.3e6) }
            val recording = File(test.targetContext.filesDir, "lora.cu8")
            if (recording.exists()) {
                ui.runOnUiThread { Radio.start(null, recording.path, 868.3e6) }
                wait { Lora.state.value.packets.isNotEmpty() }
            }
            picture("lora", 3000)
            click(text(R.string.lora_filter) + " ▾")
            picture("lora_filter")
            click(text(R.string.close))
            click(text(R.string.lora_change) + " ▾")
            picture("lora_tuning")
            ui.onNodeWithText(more).performScrollTo().performClick()
            picture("lora_tuning_more")
            click(text(R.string.close))
            click(text(R.string.lora_tools))
            picture("lora_tools")
            click(text(R.string.lora_wan))
            picture("lora_wan")
            if (recording.exists()) {
                click(text(R.string.packets))
                wait { Lora.state.value.packets.any { it.hopping } }
                picture("lora_list")
                click(text(R.string.fhss_look))
                picture("lora_hops_live", 2500)
                ui.onAllNodesWithTag("hopped")[0].performClick()
                picture("lora_hop_content", 1500)
                click(text(R.string.fhss_hop))
                picture("lora_hop")
                click(text(R.string.lora_radio))
                picture("lora_hop_radio")
                ui.runOnUiThread { ui.activity.onBackPressedDispatcher.onBackPressed() }
            }
            turn(true)
            picture("lora_lying", 2500)
        } finally {
            Radio.stop()
            wait { Radio.state.value.phase == Phase.IDLE }
            prefs.edit().apply { folded.forEach { (k, v) -> putBoolean(k, v) } }.commit()
            ui.runOnUiThread { Satellites.choose(null); Lora.set { mine.copy(status = null, packets = emptyList(), recorded = null) }; vfo?.let(Radio::tune) }
        }
    }
}
