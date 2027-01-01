package org.lizardapps.sdr

import androidx.test.platform.app.InstrumentationRegistry
import android.accessibilityservice.AccessibilityService
import android.content.Context
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test

/** The notice comes the first time, nothing gets past it, and it does not come back. What the user has accepted is put back. */
class LegalTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()
    private val prefs by lazy { ui.activity.getSharedPreferences("legal", Context.MODE_PRIVATE) }
    private val before by lazy { prefs.getInt("accepted", 0) to prefs.getLong("time", 0) }

    @After fun restore() {
        prefs.edit().clear().apply { if (before.first > 0) putInt("accepted", before.first).putLong("time", before.second) }.commit()
        Legal.testing = true
        Legal.init(ui.activity)
    }

    @Test fun once() {
        before
        Legal.testing = false
        prefs.edit().clear().commit()
        ui.runOnUiThread { Legal.init(ui.activity) }
        assertFalse(Legal.accepted.value)
        ui.onNodeWithText(ui.activity.getString(R.string.legal_title)).assertIsDisplayed()
        // the button of the system, which goes to the notice: the dispatcher of the activity is under it and would close the application
        InstrumentationRegistry.getInstrumentation().uiAutomation.performGlobalAction(AccessibilityService.GLOBAL_ACTION_BACK)
        Thread.sleep(600)
        ui.onNodeWithTag("legal_accept").assertIsDisplayed()
        assertEquals(Phase.IDLE, Radio.state.value.phase)
        ui.onNodeWithTag("legal_accept").performClick()
        ui.waitForIdle()
        ui.onNodeWithTag("legal_accept").assertDoesNotExist()
        Legal.init(ui.activity)
        assertTrue(Legal.accepted.value)
    }
}
