package org.lizardapps.sdr

import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Bitmap
import android.provider.MediaStore
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.click
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.percentOffset
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performImeAction
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextReplacement
import androidx.compose.ui.test.performTouchInput
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import java.io.File
import kotlin.math.abs

/** The time machine of the radio with the demo signals. Leaves pictures in the folder `screens`. */
class RewindTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()
    private val state get() = Rewind.state.value
    private fun wait(what: () -> Boolean) = ui.waitUntil(20_000, what)
    private fun picture(name: String) {
        repeat(10) { ui.waitForIdle(); Thread.sleep(150) }                // the screen only goes on while the test lets it
        val folder = File(ui.activity.filesDir, "screens").apply { mkdirs() }
        File(folder, "$name.jpg").outputStream().use { InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot().compress(Bitmap.CompressFormat.JPEG, 80, it) }
    }

    private val minutes = Rewind.state.value.minutes

    @After fun stop() {
        ui.runOnUiThread { Rewind.setMinutes(minutes) }
        Radio.stop()
        wait { Radio.state.value.phase == Phase.IDLE }
        ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
    }

    @Test fun goesBackAndReturns() {
        val station = Radio.state.value.vfo
        ui.runOnUiThread { Rewind.setMinutes(5); Radio.open(AppId.FM, 100.1e6, Mode.WFM); Radio.startDemo() }
        wait { state.ready }
        Thread.sleep(8000)
        ui.runOnUiThread { Radio.tune(107.0e6) }                          // another band: a new stretch
        Thread.sleep(8000)
        picture("rewind_live")
        assertTrue("${state.marks}", state.marks.isNotEmpty())
        val center = Radio.state.value.center

        ui.onNodeWithTag("time").performTouchInput { click(percentOffset(0.3f, 0.5f)) }       // over the first station
        wait { state.at != null && abs(Radio.state.value.vfo - 100.1e6) < 1 }
        assertEquals(center, Radio.state.value.center, 1.0)               // the dongle has not moved
        val at = state.at!!
        wait { state.at!! > at + 1000 }                                   // it plays
        val to = state.to
        wait { state.to > to + 1000 }                                     // and goes on recording
        picture("rewind_past")

        val before = state.at!!
        ui.onNodeWithTag("main").performTouchInput { down(percentOffset(0.5f, 0.4f)); repeat(10) { moveBy(Offset(0f, 30f)) }; up() }
        ui.runOnUiThread { Rewind.play() }
        assertTrue(state.at == null || state.at!! > before)               // pulled down: newer
        ui.runOnUiThread { Rewind.live() }
        assertEquals(107.0e6, Radio.state.value.vfo, 1.0)                 // back to what was tuned

        ui.onNodeWithTag("main").performTouchInput { down(percentOffset(0.5f, 0.55f)); repeat(10) { moveBy(Offset(0f, -30f)) }; up() }
        wait { state.at != null }                                         // pushed up: the past
        picture("rewind_pushed")
        ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        wait { ui.activity.resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE }
        ui.onNodeWithTag("time").assertIsDisplayed()
        ui.onNodeWithText(ui.activity.getString(R.string.rewind_loop)).performScrollTo().assertIsDisplayed()
        assertTrue(state.at != null)                                      // it survives turning the phone
        picture("rewind_lying")
        ui.runOnUiThread { Rewind.live(); Radio.tune(station) }
    }

    @Test fun savesTheSound() {
        ui.runOnUiThread { Rewind.setMinutes(5); Radio.open(AppId.FM, 100.1e6, Mode.WFM); Radio.startDemo() }
        wait { state.ready && state.to - state.from > 6000 }
        ui.onNode(hasText(ui.activity.getString(R.string.rewind_save)) and hasClickAction()).performClick()
        picture("rewind_save")
        ui.runOnUiThread { Rewind.save(state.to - 5000, state.to, false) }
        wait { state.saving == Saving.DONE || state.saving == Saving.FAILED }
        assertEquals(Saving.DONE, state.saving)
        val uri = MediaStore.Audio.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        ui.activity.contentResolver.query(uri, arrayOf("_id", "_size", "_display_name"), null, null, "_id DESC")!!.use {
            assertTrue(it.moveToFirst())
            assertTrue(it.getString(2), it.getString(2).startsWith("100.1000MHz_WFM_"))
            assertTrue("${it.getLong(1)}", it.getLong(1) in 940_000L..1_000_000L)
            ui.activity.contentResolver.delete(android.content.ContentUris.withAppendedId(uri, it.getLong(0)), null, null)
        }
    }

    @Test fun theMinutesCanBeWritten() {
        fun kept() = ui.activity.getSharedPreferences("rewind", 0).getInt("keep_minutes", -1)
        ui.runOnUiThread { Rewind.setMinutes(5); Radio.open(AppId.FM, 100.1e6, Mode.WFM) }
        ui.onNodeWithText(ui.activity.getString(R.string.settings)).performClick()
        val field = ui.onNodeWithTag("minutes")
        field.performScrollTo().performTextReplacement("7")
        assertEquals(5, state.minutes)                                    // not until it is accepted
        field.performImeAction()
        wait { state.minutes == 7 && kept() == 7 }
        picture("rewind_minutes")
        for (bad in listOf("0", "121", "")) { field.performTextReplacement(bad); field.performImeAction() }
        ui.waitForIdle()
        assertEquals(7, state.minutes)
        ui.onNodeWithText("30 min").performScrollTo().performClick()
        wait { state.minutes == 30 && kept() == 30 }
    }

    @Test fun theLanguageChangesAndTheRadioGoesOn() {
        val before = Language.of(ui.activity)
        ui.runOnUiThread { Radio.open(AppId.FM, 100.1e6, Mode.WFM); Radio.startDemo() }
        wait { Radio.state.value.phase == Phase.RUNNING }
        ui.onNodeWithText(ui.activity.getString(R.string.settings)).performClick()
        for ((name, settings) in listOf("日本語" to "設定", "Español" to "Ajustes", "English" to "Settings")) {
            ui.onNodeWithText(name).performScrollTo().performClick()
            ui.waitUntil(20_000) { ui.onAllNodesWithText(settings).fetchSemanticsNodes().isNotEmpty() }
            assertEquals(Phase.RUNNING, Radio.state.value.phase)
            picture("language_$settings")
        }
        ui.runOnUiThread { Language.set(ui.activity, before) }
        wait { Language.of(ui.activity) == before }
    }
}
