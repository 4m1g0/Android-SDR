package org.lizardapps.sdr

import android.content.Context
import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Bitmap
import androidx.activity.ComponentActivity
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.test.platform.app.InstrumentationRegistry
import org.lizardapps.sdr.ui.Colors
import org.lizardapps.sdr.ui.ScannerContent
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import java.io.File

/** The recordings of the scanner, in a database and a folder of the test, and its screen with made-up ones: nothing of the user is touched. */
class ScanLogTest {
    @get:Rule val ui = createAndroidComposeRule<ComponentActivity>()
    private val context: Context = InstrumentationRegistry.getInstrumentation().targetContext
    private val folder = File(context.cacheDir, "scanlog_test").apply { deleteRecursively(); mkdirs() }
    private val name = "scanlog_test.db"
    private val now = System.currentTimeMillis()

    init { context.deleteDatabase(name) }

    @After fun clean() {
        context.deleteDatabase(name)
        folder.deleteRecursively()
    }

    private fun wav(file: String, bytes: Int = 1000, age: Long = 0) = File(folder, file).apply { writeBytes(ByteArray(bytes)); setLastModified(now - age) }

    private fun recording(n: Int, minutesAgo: Int, kept: Boolean = false, bytes: Int = 1000) =
        Recording(0, now - minutesAgo * 60_000L, 446_006_250L + n, "r$n", "NFM", 2.0, 20.0, null, wav("$n.wav", bytes).path, kept)

    private fun ScanLog.names() = all().map { it.label }.toSet()

    @Test fun upgradesWithItsRecordings() {
        context.openOrCreateDatabase(name, Context.MODE_PRIVATE, null).use { db ->
            db.execSQL("CREATE TABLE tx (id INTEGER PRIMARY KEY, time INTEGER, freq INTEGER, label TEXT, mode TEXT, seconds REAL, snr REAL, ctcss REAL, path TEXT)")
            db.execSQL("INSERT INTO tx VALUES (1, 1000, 446006250, 'old', 'NFM', 2.5, 18.0, NULL, ?)", arrayOf(wav("old.wav").path))
            db.execSQL("INSERT INTO tx VALUES (2, 2000, 446018750, 'tone', 'NFM', 1.0, 12.0, 88.5, '/nowhere/gone.wav')")
            db.version = 1
        }
        ScanLog(context, name, folder).use { log ->
            val all = log.all()
            assertEquals(listOf("tone", "old"), all.map { it.label })
            assertTrue(all.none { it.kept })
            assertEquals(88.5, all[0].ctcss!!, 0.0)
            assertEquals(2.5, all[1].seconds, 0.0)
            log.keep(all[1], true)
            log.add(recording(3, 0, kept = true))
            assertEquals(setOf("old", "r3"), log.all().filter { it.kept }.map { it.label }.toSet())
            log.delete(all[0])                                      // its file is not there
            assertEquals(setOf("old", "r3"), log.names())
        }
    }

    @Test fun expires() = ScanLog(context, name, folder).use { log ->
        val played = recording(1, 120)
        for (r in listOf(played, recording(2, 120, kept = true), recording(3, 120), recording(4, 30))) log.add(r)
        log.prune(now, 60, Long.MAX_VALUE, null)                    // the user has not been told yet
        assertEquals(4, log.all().size)
        log.prune(now, 60, now - 10 * 60_000, null)                 // told ten minutes ago: the age counts from there
        assertEquals(4, log.all().size)
        log.prune(now, 0, 0, null)                                  // never
        assertEquals(4, log.all().size)
        log.prune(now, 60, 0, played.path)
        assertEquals(setOf("r1", "r2", "r4"), log.names())
        assertFalse(File(folder, "3.wav").exists())
        assertTrue(File(played.path).exists())
        log.prune(now, 60, 0, null)                                 // no longer played
        assertEquals(setOf("r2", "r4"), log.names())
        assertFalse(File(played.path).exists())
        log.erase(false)
        assertEquals(setOf("r2"), log.names())
        log.erase(true)
        assertTrue(log.all().isEmpty() && folder.list()!!.isEmpty())
    }

    @Test fun limits() = ScanLog(context, name, folder, maxRows = 3, maxBytes = 2500).use { log ->
        // Added oldest first. The kept ones are big: they neither go nor count.
        log.add(recording(1, 9, kept = true, bytes = 9000))
        for (n in 2..6) log.add(recording(n, 8 - n))
        log.add(recording(7, 1, kept = true, bytes = 9000))
        log.prune(now, 0, 0, null)
        assertEquals(setOf("r1", "r5", "r6", "r7"), log.names())    // two fit in the bytes
        for (n in 8..10) log.add(recording(n, 0, bytes = 10))
        log.prune(now, 0, 0, null)
        assertEquals(setOf("r1", "r7", "r8", "r9", "r10"), log.names())   // three rows
    }

    @Test fun orphans() = ScanLog(context, name, folder).use { log ->
        val known = recording(1, 0).also { File(it.path).setLastModified(now - 7_200_000) }
        log.add(known)
        wav("left.wav", age = 7_200_000)
        wav("recording.wav", age = 60_000)                          // the one being written now is recent
        wav("notes.txt", age = 7_200_000)
        log.prune(now, 60, Long.MAX_VALUE, null)
        assertEquals(setOf("1.wav", "recording.wav", "notes.txt"), folder.list()!!.toSet())
    }

    @Test fun pictureUpright() = picture("scanner", ActivityInfo.SCREEN_ORIENTATION_PORTRAIT, Configuration.ORIENTATION_PORTRAIT)

    @Test fun pictureLyingDown() = picture("scanner_lying", ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE, Configuration.ORIENTATION_LANDSCAPE)

    private fun picture(file: String, ask: Int, expected: Int) {
        ui.activity.requestedOrientation = ask
        ui.waitUntil(15_000) { ui.activity.resources.configuration.orientation == expected }
        val rows = listOf(2 to true, 7 to false, 26 to false, 41 to true, 55 to false, 58 to false).mapIndexed { i, (ago, kept) ->
            Recording(i + 1L, now - ago * 60_000L, 446_006_250L + 12_500 * i, "PMR ${i + 1}", "NFM", 3.0 + i, 24.0 - i, if (i == 1) 88.5 else null, "/nowhere/$i.wav", kept)
        }
        val state = ScanState(own = listOf(ScanChannel(145_700_000, "Repeater", Mode.NFM, 12_500, true), ScanChannel(156_800_000, "", Mode.NFM, 25_000)),
            channels = 18, low = 445.9e6, high = 446.3e6, log = rows, minutes = 60, since = now - 5 * 60_000, bytes = 11_500_000, keptBytes = 800_000)
        ui.setContent {
            MaterialTheme(colorScheme = Colors) {
                Surface(Modifier.fillMaxSize(), color = Colors.background) {
                    Column(Modifier.safeDrawingPadding().testTag("screen")) { ScannerContent(state, true) }
                }
            }
        }
        ui.waitForIdle()
        Thread.sleep(1500)
        val screens = File(context.filesDir, "screens").apply { mkdirs() }
        val b = InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot()
        File(screens, "$file.jpg").outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 85, it) }
        val screen = ui.onNodeWithTag("screen").fetchSemanticsNode().size.height
        val main = ui.onNodeWithTag("main").fetchSemanticsNode().size.height
        assertTrue("$main of $screen", main >= screen / 2)
        ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
    }
}
