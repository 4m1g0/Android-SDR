package org.lizardapps.sdr

import android.content.ContentUris
import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Bitmap
import android.provider.MediaStore
import androidx.annotation.StringRes
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.getUnclippedBoundsInRoot
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasTestTag
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithTag
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.onRoot
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performScrollToIndex
import androidx.compose.ui.test.performScrollToNode
import androidx.compose.ui.unit.DpRect
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.max
import androidx.core.content.edit
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import java.io.File

/** The time machine, the past of the sensors and the filters of the calls, in Spanish, upright and lying down. Leaves pictures in the folder `screens`. */
class TimeLookTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()
    private val state get() = Rewind.state.value
    private val minutes = Rewind.state.value.minutes
    private lateinit var language: String
    private var hint = true
    private var tuned = emptyMap<String, Any?>()         // what the radio remembers: each application its frequency
    private val calls = (Calls.list(AppId.TETRA).value + Calls.list(AppId.DMR).value).map { it.key }.toSet()
    private val dmrFilter = Calls.filter(AppId.DMR).value
    private val filter = Calls.filter(AppId.TETRA).value

    private fun text(@StringRes id: Int, vararg a: Any) = ui.activity.getString(id, *a)
    private fun wait(what: () -> Boolean) = ui.waitUntil(30_000, what)
    private fun prefs() = ui.activity.getSharedPreferences("rewind", 0)
    private fun shown(text: String) = ui.onAllNodesWithText(text).fetchSemanticsNodes().isNotEmpty()
    private fun bounds(tag: String) = ui.onNodeWithTag(tag).getUnclippedBoundsInRoot()

    private fun picture(name: String) {
        repeat(8) { ui.waitForIdle(); Thread.sleep(150) }
        val folder = File(ui.activity.filesDir, "screens").apply { mkdirs() }
        File(folder, "look_$name.jpg").outputStream().use { InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot().compress(Bitmap.CompressFormat.JPEG, 80, it) }
    }

    private fun turn(wide: Boolean) {
        ui.activity.requestedOrientation = if (wide) ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE else ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        val want = if (wide) Configuration.ORIENTATION_LANDSCAPE else Configuration.ORIENTATION_PORTRAIT
        wait { ui.activity.resources.configuration.orientation == want }
        ui.waitForIdle()
    }

    @Before fun spanish() {
        language = Language.of(ui.activity)
        hint = prefs().getBoolean("hint", true)
        tuned = ui.activity.getSharedPreferences("radio", 0).all.toMap()
        ui.runOnUiThread { Language.set(ui.activity, "es") }
        wait { Language.of(ui.activity) == "es" && shown("Ajustes") }
        turn(false)
    }

    @After fun restore() {
        ui.runOnUiThread { Rewind.live(); History.live(); Rewind.setMinutes(minutes) }
        Radio.stop()
        wait { Radio.state.value.phase == Phase.IDLE }
        Calls.stopped()                                     // the invented ones that were talking: a live call cannot be erased
        for (app in listOf(AppId.TETRA, AppId.DMR)) {
            Calls.list(app).value.filter { it.key !in calls }.forEach(Calls::erase)
            wait { Calls.list(app).value.all { it.key in calls } }           // erasing goes on apart
        }
        Calls.setFilter(AppId.TETRA) { filter }
        Calls.setFilter(AppId.DMR) { dmrFilter }
        prefs().edit { putBoolean("hint", hint) }
        ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
        ui.runOnUiThread { Language.set(ui.activity, language) }
        wait { Language.of(ui.activity) == language }
        Thread.sleep(500)                                     // the last changes of the radio are written apart
        ui.activity.getSharedPreferences("radio", 0).edit {
            clear()
            for ((k, v) in tuned) when (v) { is Int -> putInt(k, v); is Long -> putLong(k, v); is Boolean -> putBoolean(k, v); is Float -> putFloat(k, v); is String -> putString(k, v) }
        }
    }

    private val audio = MediaStore.Audio.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
    private fun recordings() = ui.activity.contentResolver.query(audio, arrayOf("_id"), "_display_name LIKE '%MHz_WFM_%'", null, null)!!.use {
        buildSet { while (it.moveToNext()) add(it.getLong(0)) }
    }

    private fun inside(tag: String) {
        ui.onNodeWithTag(tag).assertIsDisplayed()
        val b = bounds(tag)
        val screen = ui.onRoot().getUnclippedBoundsInRoot()
        assertTrue("$tag $b in $screen", b.left >= screen.left && b.right <= screen.right && b.top >= screen.top && b.bottom <= screen.bottom)
    }

    @Test fun theTimeMachine() {
        ui.runOnUiThread { Rewind.setMinutes(5); Radio.open(AppId.FM, 100.1e6, Mode.WFM); Radio.startDemo() }
        wait { state.ready && state.to - state.from > 8000 }
        inside("save")
        var save = bounds("save")
        var line = bounds("time")
        assertTrue("$save over $line", line.top - save.bottom in (-4).dp..12.dp)
        ui.onNodeWithText("⏱ " + text(R.string.rewind)).assertIsDisplayed()
        picture("fm_live")

        ui.onNodeWithTag("save").performClick()
        ui.onNodeWithText(text(R.string.rewind_what)).assertIsDisplayed()
        ui.onNodeWithText(text(R.string.rewind_for)).assertIsDisplayed()
        ui.onNodeWithText(text(R.string.rewind_audio)).assertIsDisplayed()
        ui.onNodeWithText(text(R.string.rewind_iq)).assertIsDisplayed()
        picture("fm_dialog")
        ui.onNodeWithText(text(R.string.cancel)).performClick()

        ui.runOnUiThread { val from = state.from; Rewind.seek(from + 1000); Rewind.loop(); Rewind.seek(from + 5000); Rewind.loop() }
        wait { state.loop != null && shown(text(R.string.rewind_save_loop)) }
        inside("save")
        ui.onNodeWithText(text(R.string.go_live)).assertIsDisplayed()
        picture("fm_loop")

        val before = recordings()
        try {
            ui.onNodeWithTag("save").performClick()
            ui.onNode(hasText(text(R.string.rewind_save)) and hasClickAction()).performClick()     // the one of the dialog: the other says "the loop"
            wait { shown(text(R.string.rewind_share)) }
            ui.onNodeWithText(text(R.string.rewind_share)).assertIsDisplayed()
            assertEquals(1, (recordings() - before).size)
            picture("fm_saved")
        } finally {
            for (id in recordings() - before) ui.activity.contentResolver.delete(ContentUris.withAppendedId(audio, id), null, null)
        }

        turn(true)
        inside("save")
        save = bounds("save")
        line = bounds("time")
        assertTrue("$save beside $line", save.left >= line.right - 1.dp && save.top < line.bottom && save.bottom > line.top)
        ui.onNodeWithText(text(R.string.rewind_loop_end)).performScrollTo().assertIsDisplayed()
        picture("fm_lying")

        turn(false)
        ui.runOnUiThread { Rewind.live(); Rewind.setMinutes(0) }
        wait { shown(text(R.string.rewind_switch_on)) }
        picture("fm_off")
        ui.onNodeWithText(text(R.string.rewind_switch_on)).performClick()
        wait { state.minutes == Rewind.DEFAULT }
    }

    /** At least 6 dp between any two of the controls over the list. */
    private fun apart(tags: List<String>) {
        fun gap(a: DpRect, b: DpRect) = max(max(a.left - b.right, b.left - a.right), max(a.top - b.bottom, b.top - a.bottom))
        val all = tags.associateWith { inside(it); bounds(it) }
        for ((i, a) in tags.withIndex()) for (b in tags.drop(i + 1)) assertTrue("$a ${all[a]} $b ${all[b]}", gap(all.getValue(a), all.getValue(b)) >= 5.9.dp)
    }

    private val chips = listOf("f-slot", "f-unheard", "f-kept", "f-search")

    /** Calls wholly in sight, without having scrolled. */
    private fun rows(): Int {
        ui.waitForIdle()
        val list = ui.onNodeWithTag("calls").fetchSemanticsNode().boundsInRoot
        return ui.onAllNodesWithTag("call").fetchSemanticsNodes().count { it.positionInRoot.y >= list.top - 1 && it.positionInRoot.y + it.size.height <= list.bottom + 1 }
    }

    /** One call talking in each of the [slots], and some that ended. */
    private fun invent(app: AppId, slots: Int) {
        for (i in 0 until slots + 4) {
            val live = i >= 4
            Calls.message(app, JSONObject().put("type", "call").put("event", if (live) "update" else "end").put("call", JSONObject().put("id", 990_000 + i).put("slot", i % slots + 1)
                .put("t_start", System.currentTimeMillis() / 1000.0 - (slots + 4 - i)).put("duration", 3.0).put("group", true).put("dst", 999_002).put("src", 999_010 + i).put("late_entry", i == 0)), 0)
        }
        wait { Calls.list(app).value.count { it.dst == "999002" } == slots + 4 }
    }

    private fun calls(app: AppId, name: String, center: Double, channel: Double, slots: Int) {
        ui.runOnUiThread { Radio.open(app); Calls.setFilter(app) { CallFilter() } }
        wait { Radio.state.value.app == app }
        ui.runOnUiThread { Radio.tune(channel) }
        val file = File(ui.activity.filesDir, "$name.cu8")
        if (file.exists()) ui.runOnUiThread { Radio.start(null, file.path, center) }
        if (file.exists()) Thread.sleep(6000)
        invent(app, slots)
        picture("${name}_top")
        for (n in 1..slots) inside("slot$n")
        inside("status")
        inside("auto")
        inside("f-filter")
        inside("f-storage")
        assertTrue("upright: ${rows()} calls", rows() >= 4)
        assertTrue("${bounds("spectrum")}", bounds("spectrum").run { bottom - top } >= 120.dp)
        assertTrue("folded", ui.onAllNodesWithTag("f-slot").fetchSemanticsNodes().isEmpty())

        ui.onNodeWithTag("f-filter").performClick()
        apart(chips)
        picture("${name}_filters")
        ui.runOnUiThread { Calls.setFilter(app) { CallFilter(text = "nobody has this") } }
        ui.onNodeWithTag("calls").performScrollToNode(hasText(text(R.string.call_clear_filters)))
        ui.onNodeWithText(text(R.string.call_no_match)).assertIsDisplayed()
        picture("${name}_nothing")
        ui.onNodeWithText(text(R.string.call_clear_filters)).performClick()
        wait { Calls.filter(app).value == CallFilter() }
        ui.onNodeWithTag("f-filter").performClick()                         // folded again

        ui.onNodeWithTag("calls").performScrollToNode(hasTestTag("tabs"))
        ui.onNode(hasText(text(R.string.call_network)) and hasClickAction()).performScrollTo().performClick()
        ui.onNodeWithTag("calls").performScrollToNode(hasTestTag("tabs"))
        picture("${name}_network")
        ui.onNode(hasText(text(R.string.call_calls, Calls.list(app).value.size)) and hasClickAction()).performScrollTo().performClick()
        ui.onNodeWithTag("calls").performScrollToIndex(0)

        turn(true)
        picture("${name}_lying")
        for (n in 1..slots) inside("slot$n")
        inside("status")
        assertTrue("lying: ${rows()} calls", rows() >= 2)
        assertTrue("${bounds("spectrum")}", bounds("spectrum").run { bottom - top } >= 120.dp)
        ui.onNodeWithTag("f-filter").performClick()
        ui.onNodeWithTag("calls").performScrollToNode(hasTestTag("f-search"))
        apart(chips)
        picture("${name}_lying_filters")
    }

    @Test fun theCallsOfTetra() = calls(AppId.TETRA, "tetra", 392.0e6, 392.1e6, 4)

    @Test fun theCallsOfDmr() = calls(AppId.DMR, "dmr", 446.22025e6, 446.15625e6, 2)

    @Test fun theSensors() {
        ui.runOnUiThread { Radio.open(AppId.ISM) }
        wait { Radio.state.value.app == AppId.ISM }           // the change goes apart: tuned before, it would tune the one before
        ui.runOnUiThread {
            Radio.tune(433.92e6)
            Feeds.clearIsm()          // other tests of the same run leave theirs in the list
        }
        ui.onNodeWithText(text(R.string.ism_empty)).assertExists()
        picture("ism_empty")
        val file = File(ui.activity.filesDir, "ism.cu8")
        if (!file.exists()) return
        ui.runOnUiThread { Radio.start(null, file.path, 433.92e6) }
        wait { ui.onAllNodesWithTag("time").fetchSemanticsNodes().isNotEmpty() && Feeds.ism.value.devices.isNotEmpty() }
        Thread.sleep(5000)
        inside("views")
        inside("unknown")
        inside("clear")
        ui.onAllNodes(hasText(Feeds.ism.value.devices.first().title) and hasClickAction()).onFirst().performClick()
        picture("ism_list")
        ui.runOnUiThread { History.seek(Feeds.ism.value.packets.first().time - 1000) }
        ui.onNodeWithText(text(R.string.go_live)).assertIsDisplayed()
        picture("ism_past")
        turn(true)
        ui.onNodeWithText(text(R.string.go_live)).assertIsDisplayed()
        ui.onNodeWithTag("views").assertIsDisplayed()
        picture("ism_lying")
        ui.runOnUiThread { History.live() }
    }
}
