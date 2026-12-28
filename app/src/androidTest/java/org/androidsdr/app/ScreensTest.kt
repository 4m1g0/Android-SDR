package org.androidsdr.app

import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Bitmap
import androidx.annotation.StringRes
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasSetTextAction
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performTextInput
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.test.click
import androidx.compose.ui.test.percentOffset
import androidx.compose.ui.test.hasTestTag
import androidx.compose.ui.test.onNodeWithTag
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import java.io.File

/** Goes through the screens with the demo signals. Run it with `am instrument` (README): Gradle's own task uninstalls the application afterwards. */
class ScreensTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()

    private fun text(@StringRes id: Int, vararg a: Any) = ui.activity.getString(id, *a)
    private fun click(t: String) = ui.onAllNodes(hasText(t) and hasClickAction()).onFirst().performClick()
    private fun wait(what: () -> Boolean) = ui.waitUntil(15_000, what)

    private fun open(app: AppId) {
        wait { ui.onAllNodes(hasTestTag("apps")).fetchSemanticsNodes(atLeastOneRootRequired = false).isNotEmpty() }
        ui.onNodeWithTag("apps").performClick()
        ui.onNode(hasText(text(app.title)) and hasText(app.icon)).performClick()
        wait { Radio.state.value.app == app }
    }

    @After fun stop() {
        Radio.stop()
        wait { Radio.state.value.phase == Phase.IDLE }
    }

    @Test fun analyzerOpensAStationInTheRadio() {
        val before = Feeds.sweep.value
        open(AppId.SWEEP)
        click(text(R.string.demo))
        ui.runOnUiThread { Feeds.setRange(88e6, 108e6) }
        wait { Feeds.sweep.value.signals.size >= 10 }
        click(text(R.string.custom))
        ui.onNodeWithText(text(R.string.range)).assertIsDisplayed()
        click(text(R.string.cancel))
        val first = Feeds.sweep.value.signals.first()
        assertEquals(88.5e6, first.freq, 5e3)
        ui.onAllNodes(hasText(text(R.string.sig_broadcast)) and hasClickAction()).onFirst().performClick()
        click(text(R.string.sig_broadcast) + " · " + text(R.string.app_fm) + " WFM")
        wait { Radio.state.value.app == AppId.FM && Radio.state.value.phase == Phase.RUNNING }
        assertEquals(88.5e6, Radio.state.value.vfo, 1.0)
        ui.runOnUiThread { Feeds.setRange(before.start, before.stop) }
    }

    @Test fun scannerRecordsAndPlays() {
        val recordings = Feeds.scan.value.log.size
        open(AppId.SCANNER)
        click(text(R.string.demo))
        click(text(R.string.add_channel))
        ui.onAllNodes(hasSetTextAction())[0].performTextInput("145.7")
        ui.onAllNodes(hasSetTextAction())[1].performTextInput("test")
        click(text(R.string.accept))
        wait { Feeds.scan.value.own.any { it.freq == 145_700_000L } }
        if (ScanPreset.PMR446 !in Feeds.scan.value.presets) ui.runOnUiThread { Feeds.togglePreset(ScanPreset.PMR446) }
        wait { (Feeds.scan.value.hit?.seconds ?: 0.0) > 3 }
        click(text(R.string.skip))
        wait { Feeds.scan.value.log.size > recordings }
        val r = Feeds.scan.value.log.first()
        ui.onAllNodesWithText("▶")[1].performClick()                // the newest recording: the first one is the time line's
        ui.onNodeWithText("■").assertIsDisplayed()
        ui.onNodeWithText("■").performClick()
        ui.onAllNodesWithText("▶").onFirst().performClick()         // the time line starts at the oldest, which the list has to show
        ui.waitUntil(5_000) { ui.onAllNodesWithText("■").fetchSemanticsNodes().isNotEmpty() }
        ui.onNodeWithText("■").assertIsDisplayed()
        ui.onNodeWithText("❚❚").performClick()
        ui.runOnUiThread {
            Feeds.scan.value.own.filter { it.label == "test" }.forEach(Feeds::removeChannel)
            Feeds.delete(r)
        }
        wait { Feeds.scan.value.log.none { it.id == r.id } }
    }

    @Test fun everyScreenOpens() {
        for (a in AppId.entries) {
            open(a)
            click(text(R.string.settings))
            ui.waitForIdle()
            click(text(R.string.settings))
        }
        for (a in listOf(AppId.TETRA, AppId.DMR)) {
            open(a)
            val old = Feeds.voice(a).value.slot
            click(text(R.string.slot, 2))
            wait { Feeds.voice(a).value.slot == "2" }
            Feeds.setSlot(a, old)
        }
    }

    /** Lying down, what is looked at takes most of the height. Leaves a picture of every screen in the folder `screens` of the application. */
    @Test fun lyingDown() {
        val files = mapOf(AppId.ADSB to ("adsb" to 1090e6), AppId.AIS to ("ais" to 162e6), AppId.TETRA to ("tetra" to 392.0e6), AppId.DMR to ("dmr" to 446.22025e6),
            AppId.APRS to ("aprs" to 144.864e6), AppId.SONDE to ("sonde" to 403.0e6), AppId.ISM to ("ism" to 433.92e6), AppId.LORA to ("lora" to 868.3e6), AppId.SAT to ("lrpt" to 137.8e6))
        val channels = mapOf(AppId.TETRA to 392.1e6, AppId.DMR to 446.15625e6, AppId.APRS to 144.8e6, AppId.SONDE to 403e6, AppId.ISM to 433.92e6, AppId.LORA to 868.1e6, AppId.SAT to 137.9e6)
        val folder = File(ui.activity.filesDir, "screens").apply { mkdirs() }
        ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        wait { ui.activity.resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE }
        for (a in AppId.entries) {
            open(a)
            val file = files[a]?.let { File(ui.activity.filesDir, it.first + ".cu8") }?.takeIf { it.exists() }
            val before = Radio.state.value.vfo
            channels[a]?.let { f -> ui.runOnUiThread { Radio.tune(f) } }
            if (file != null) ui.runOnUiThread { Radio.start(null, file.path, files.getValue(a).second) } else if (a.demo) click(text(R.string.demo))
            if (a == AppId.ANTENNA) {
                picture(folder, "ANTENNA_design")
                click(text(R.string.field_test))
                ui.runOnUiThread { Antennas.open(Antennas.saveTest(FieldTest("", "ScreensTest", 0, before))) }
            }
            picture(folder, a.name)
            val height = ui.onNodeWithTag("main").fetchSemanticsNode().size.height
            assertTrue("$a: $height", height > 0.65 * ui.activity.window.decorView.height)
            Radio.stop()
            wait { Radio.state.value.phase == Phase.IDLE }
            if (a == AppId.ANTENNA) ui.runOnUiThread { Antennas.close(); Antennas.state.value.tests.filter { it.name == "ScreensTest" }.forEach(Antennas::deleteTest) }
            if (a in channels) ui.runOnUiThread { Radio.tune(before) }
        }
        ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
    }

    private fun picture(folder: File, name: String) {
        ui.waitForIdle()
        Thread.sleep(6000)
        ui.waitForIdle()
        Thread.sleep(400)
        val b = InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot()
        File(folder, "$name.jpg").outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 80, it) }
    }

    /** Going back in the maps and in the sensors, and returning. Needs the recordings. */
    @Test fun goesBackInTime() {
        val folder = File(ui.activity.filesDir, "screens").apply { mkdirs() }
        for ((a, name, hz) in listOf(Triple(AppId.ADSB, "adsb", 1090e6), Triple(AppId.ISM, "ism", 433.92e6))) {
            open(a)
            if (a == AppId.ISM) ui.runOnUiThread { Radio.tune(hz) }
            ui.runOnUiThread { Radio.start(null, File(ui.activity.filesDir, "$name.cu8").path, hz) }
            wait { ui.onAllNodes(hasTestTag("time")).fetchSemanticsNodes(atLeastOneRootRequired = false).isNotEmpty() }
            Thread.sleep(6000)
            ui.onNodeWithTag("time").performTouchInput { click(percentOffset(0.45f, 0.5f)) }
            wait { History.past.value.at != null }
            picture(folder, "past_$name")
            ui.onNodeWithText("60×").performClick()
            ui.onNodeWithText("▶").performClick()
            wait { History.past.value.at == null }          // it catches up
            Radio.stop()
            wait { Radio.state.value.phase == Phase.IDLE }
        }
    }

    /** The packet, its chirps and the explanation of a symbol, in both positions. */
    @Test fun loraShowsItsSymbols() {
        val folder = File(ui.activity.filesDir, "screens").apply { mkdirs() }
        open(AppId.LORA)
        // The recording is LoRaWAN of 125 kHz around 868.3 MHz: not with the settings and the frequency of whoever uses the phone.
        val mine = Lora.state.value
        val vfo = Radio.state.value.vfo
        ui.runOnUiThread { Lora.set { LoraState() }; Radio.tune(868.3e6) }
        try {
            ui.runOnUiThread { Radio.start(null, File(ui.activity.filesDir, "lora.cu8").path, 868.3e6) }
            wait { Lora.state.value.packets.isNotEmpty() }
            picture(folder, "lora_list")
            ui.onAllNodes(hasTestTag("packet")).onFirst().performClick()
            ui.onAllNodes(hasText(ui.activity.getString(R.string.lora_symbol))).onFirst().performClick()
            picture(folder, "lora_symbols")
            ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
            wait { ui.activity.resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE }
            picture(folder, "lora_lying")
            ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
        } finally {
            stop()
            ui.runOnUiThread { Lora.set { mine.copy(status = null, packets = emptyList(), recorded = null) }; Radio.tune(vfo) }
        }
    }

    @Test fun analyzerGoesBack() {
        val folder = File(ui.activity.filesDir, "screens").apply { mkdirs() }
        open(AppId.SWEEP)
        click(text(R.string.demo))
        wait { Feeds.sweep.value.signals.isNotEmpty() }
        Thread.sleep(8000)
        ui.waitForIdle()
        ui.onNodeWithTag("time").performTouchInput { click(percentOffset(0.45f, 0.5f)) }
        wait { History.past.value.at != null }
        picture(folder, "past_sweep")
    }
}
