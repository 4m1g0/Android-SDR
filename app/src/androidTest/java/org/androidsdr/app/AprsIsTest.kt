package org.androidsdr.app

import android.content.Context
import android.graphics.Bitmap
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.assertIsOff
import androidx.compose.ui.test.assertIsOn
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performSemanticsAction
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextInput
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.ExternalResource
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.OutputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.CopyOnWriteArrayList
import kotlin.concurrent.thread
import kotlin.math.abs

/**
 * APRS-IS against a server of our own on 127.0.0.1: nothing leaves the phone. Invented stations over Madrid and the callsign N0CALL.
 * What the user had chosen is put back. Leaves pictures of the dialog in the folder `screens`.
 */
class AprsIsTest {
    /** One connection to the server: the lines it got, byte for byte. */
    private class Peer(val socket: Socket, accept: Boolean) {
        val lines = CopyOnWriteArrayList<ByteArray>()
        private val out: OutputStream = socket.getOutputStream()
        val login get() = lines.firstOrNull()?.let { String(it, Charsets.US_ASCII).trimEnd() }

        /** What came after the login, as Latin-1: a character for each byte. */
        val after get() = lines.drop(1).map { String(it, Charsets.ISO_8859_1) }

        init {
            thread {
                runCatching {
                    send("# test server")
                    val input = socket.getInputStream()
                    val line = ByteArrayOutputStream()
                    while (true) {
                        val b = input.read()
                        if (b < 0) break
                        line.write(b)
                        if (b != '\n'.code) continue
                        lines.add(line.toByteArray())
                        line.reset()
                        if (lines.size == 1) {
                            val words = login!!.split(' ')
                            send("# logresp ${words[1]} ${if (accept && words[3] != "-1") "verified" else "unverified"}, server TEST")
                        }
                    }
                }
            }
        }

        fun send(line: String) = out.write((line + "\r\n").toByteArray(Charsets.ISO_8859_1))
    }

    private class Server {
        @Volatile var accept = true
        val peers = CopyOnWriteArrayList<Peer>()
        private val socket = ServerSocket(0, 5, InetAddress.getByName("127.0.0.1"))
        val address get() = "127.0.0.1" to socket.localPort

        init {
            thread { runCatching { while (true) peers.add(Peer(socket.accept(), accept)) } }
        }

        fun close() {
            socket.close()
            peers.forEach { it.socket.close() }
        }
    }

    private val server = Server()
    private val context get() = InstrumentationRegistry.getInstrumentation().targetContext
    @Volatile private var receiving = false

    /** Before the activity starts, so that not even what the user has switched on goes to the real network; and back after it has gone. */
    @get:Rule(order = 0) val network = object : ExternalResource() {
        private val address = AprsIs.address
        private val home = AprsIs.home
        private val receives = AprsIs.receiving
        private val heard = AprsIs.heard
        private val retry = AprsIs.retryMs
        private lateinit var settings: IsSettings

        override fun before() {
            AprsIs.address = server.address
            AprsIs.home = { 40.4168 to -3.7038 }
            AprsIs.receiving = { receiving }
            AprsIs.heard = { setOf("TEST9") }
            AprsIs.retryMs = 1500
            AprsIs.init(context)
            settings = AprsIs.state.value.settings
            AprsIs.set { IsSettings() }
            AprsIs.reset()
        }

        override fun after() {
            AprsIs.set { IsSettings() }
            AprsIs.reset()
            Thread.sleep(500)                   // the thread lets go of the connection
            server.close()
            AprsIs.address = address
            AprsIs.home = home
            AprsIs.receiving = receives
            AprsIs.heard = heard
            AprsIs.retryMs = retry
            AprsIs.set { settings }
        }
    }
    @get:Rule(order = 1) val ui = createAndroidComposeRule<MainActivity>()

    @Before fun fresh() {
        AprsIs.set { IsSettings() }
        AprsIs.reset()
    }

    @After fun quiet() {
        receiving = false
        AprsIs.watching(false)
    }

    private fun wait(what: String, seconds: Int = 10, done: () -> Boolean) {
        val end = System.currentTimeMillis() + seconds * 1000
        while (!done()) {
            assertTrue("$what: ${AprsIs.state.value}; ${server.peers.map { it.login to it.after }}", System.currentTimeMillis() < end)
            Thread.sleep(50)
        }
    }

    private val state get() = AprsIs.state.value
    private val gate = IsSettings(licensed = true, callsign = "N0CALL-10", passcode = 13023, upload = true)

    private fun packet(info: String, path: String = "WIDE1-1*,WIDE2-1", src: String = "TEST1-9", dst: String = "APRS") =
        JSONObject().put("type", "packet").put("src", src).put("dst", dst).put("path", path).put("info_hex", info.toByteArray(Charsets.ISO_8859_1).joinToString("") { "%02x".format(it) })

    private fun verified(): Peer {
        receiving = true
        AprsIs.set { gate }
        wait("verified") { state.link == IsLink.VERIFIED }
        return server.peers.last()
    }

    @Test fun nothingByDefault() {
        assertEquals(IsSettings(), state.settings)
        AprsIs.watching(true)
        receiving = true
        AprsIs.received(packet(">hello"), false)
        Thread.sleep(2000)
        assertTrue(server.peers.isEmpty())
        assertEquals(IsLink.OFF, state.link)
    }

    @Test fun callsigns() {
        assertTrue(AprsIs.valid("N0CALL") && AprsIs.valid("n0call-10") && AprsIs.valid("EA4XYZ-9"))
        assertFalse(AprsIs.valid("TEST") || AprsIs.valid("") || AprsIs.valid("N0CALL-") || AprsIs.valid("N0CALL-100") || AprsIs.valid("N0 CALL"))
        assertTrue(AprsIs.matches("N0CALL", 13023) && AprsIs.matches("n0call-10", 13023))
        assertFalse(AprsIs.matches("N0CALL", 13022) || AprsIs.matches("N0CALL", null) || AprsIs.matches("TEST", 13023))
    }

    @Test fun showsTheOthers() {
        AprsIs.set { it.copy(show = true) }
        Thread.sleep(1500)
        assertTrue("nobody looks", server.peers.isEmpty())
        AprsIs.watching(true)
        wait("reading") { state.link == IsLink.READING }
        val peer = server.peers.single()
        val version = context.packageManager.getPackageInfo(context.packageName, 0).versionName
        assertEquals("user N0CALL pass -1 vers AndroidSDR $version filter r/40.4/-3.7/100", peer.login)
        assertEquals("TEST", state.server)
        peer.send("# keepalive")
        // Mic-E: 40° 25.00' N, 3° 42.23' W, with two bytes that are not printable.
        peer.send("TEST1>TP2UPP,TCPIP*,qAC,TEST:`yF3l\u001c\u001c>/")
        peer.send("TEST2-9>APRS,WIDE1-1*,qAR,TEST3:!4030.00N/00340.00W>caf\u00e9")
        peer.send("TEST4>APRS:>no position")
        peer.send("TEST9>APRS:!4020.00N/00340.00W>heard here too")
        wait("stations") { state.targets.size >= 2 }
        assertEquals(setOf("TEST1", "TEST2-9"), state.targets.map { it.id }.toSet())
        val mice = state.targets.first { it.id == "TEST1" }
        assertTrue(abs(mice.lat!! - 40.416667) < 1e-5 && abs(mice.lon!! + 3.703833) < 1e-5)
        assertTrue(mice.json.getBoolean("net"))
        assertEquals("/>", mice.json.getString("symbol"))
        assertEquals("café", state.targets.first { it.id == "TEST2-9" }.json.getString("comment"))
        // Heard here now: it leaves the list of the others at once.
        AprsIs.received(packet(">on the air", src = "TEST2-9"), false)
        assertEquals(listOf("TEST1"), state.targets.map { it.id })
        AprsIs.set { it.copy(show = false) }
        assertTrue(state.targets.isEmpty())
        wait("closed") { state.link == IsLink.OFF }
    }

    @Test fun withoutLicenceNothingIsSent() {
        receiving = true
        AprsIs.watching(true)
        for (licensed in listOf(false, null)) {
            AprsIs.set { gate.copy(show = true, licensed = licensed, sharePosition = true) }
            assertFalse(state.settings.upload || state.settings.sharePosition)
            wait("reading") { state.link == IsLink.READING }
            AprsIs.received(packet(">hello"), false)
        }
        AprsIs.set { gate.copy(passcode = 1) }
        assertFalse(state.settings.upload)
        Thread.sleep(1500)
        for (p in server.peers) {
            assertTrue(p.login!!, " pass -1 " in p.login!!)
            assertTrue(p.after.toString(), p.after.isEmpty())
        }
    }

    @Test fun gateSendsOnlyWhatItMay() {
        val peer = verified()
        assertTrue(peer.login!!, peer.login!!.startsWith("user N0CALL-10 pass 13023 vers AndroidSDR ") && "filter" !in peer.login!!)
        val mice = "`yF3l\u001c\u001c>/\u0000\u00ff"
        AprsIs.received(packet(mice, dst = "TP2UPP"), false)
        AprsIs.received(packet(mice, dst = "TP2UPP", path = "WIDE2-1"), false)         // the same by another way
        AprsIs.received(packet(">demo"), true)
        for (no in listOf("TCPIP", "TCPXX*", "NOGATE", "RFONLY")) AprsIs.received(packet(">not $no", path = "WIDE1-1,$no"), false)
        AprsIs.received(packet("?APRS?"), false)
        AprsIs.received(packet("}TEST5>APRS,TCPIP,TEST1-9*:>from the Internet"), false)
        AprsIs.received(packet("}TEST5>APRS,TCPXX*:>from the Internet"), false)
        AprsIs.received(packet("}TEST5>APRS,WIDE1-1:?APRS?"), false)
        AprsIs.received(packet("}rubbish"), false)
        AprsIs.received(packet("\r\n"), false)
        AprsIs.received(packet("}TEST5>APRS,WIDE1-1:>third party"), false)
        AprsIs.received(packet(">cut\rTEST6>APRS:>injected"), false)
        AprsIs.received(JSONObject().put("src", "TEST1-9").put("dst", "APRS").put("path", ""), false)        // not a frame that may be passed on
        AprsIs.received(packet(">last", path = ""), false)
        wait("four lines") { state.uploaded == 4 && peer.after.size == 4 }
        Thread.sleep(500)
        assertEquals(listOf("TEST1-9>TP2UPP,WIDE1-1*,WIDE2-1,qAO,N0CALL-10:$mice\r\n", "TEST5>APRS,WIDE1-1,qAO,N0CALL-10:>third party\r\n",
            "TEST1-9>APRS,WIDE1-1*,WIDE2-1,qAO,N0CALL-10:>cut\r\n", "TEST1-9>APRS,qAO,N0CALL-10:>last\r\n"), peer.after)
        // The place of the gate only if asked, and once.
        AprsIs.set { it.copy(sharePosition = true) }
        wait("beacon") { server.peers.last().after.any { "APZASD" in it } }
        Thread.sleep(500)
        assertEquals(1, server.peers.sumOf { p -> p.after.count { "APZASD" in it } })
        assertEquals("N0CALL-10>APZASD,TCPIP*:!4025.20NR00342.00W&AndroidSDR receive-only gate\r\n", server.peers.last().after.first { "APZASD" in it })
    }

    @Test fun connectsAgainAndNeverSendsLate() {
        val first = verified()
        first.socket.close()
        wait("lost") { state.link != IsLink.VERIFIED }
        AprsIs.received(packet(">while there was no link"), false)
        wait("again") { server.peers.size == 2 && state.link == IsLink.VERIFIED }
        AprsIs.received(packet(">after"), false)
        val second = server.peers.last()
        wait("sent") { second.after.isNotEmpty() }
        Thread.sleep(500)
        assertEquals(listOf("TEST1-9>APRS,WIDE1-1*,WIDE2-1,qAO,N0CALL-10:>after\r\n"), second.after)
        assertNull(state.error)
    }

    @Test fun refusedLogin() {
        server.accept = false
        receiving = true
        AprsIs.set { gate }
        wait("refused") { state.link == IsLink.REFUSED }
        assertEquals(context.getString(R.string.is_error_refused), state.error)
        AprsIs.received(packet(">hello"), false)
        Thread.sleep(1000)
        assertTrue(server.peers.single().after.isEmpty())
        assertEquals(0, state.uploaded)
    }

    private fun picture(name: String) {
        ui.waitForIdle()
        Thread.sleep(1000)
        val b = InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot()
        File(File(context.filesDir, "screens").apply { mkdirs() }, "$name.jpg").outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 80, it) }
    }

    @Test fun dialog() {
        val prefs = context.getSharedPreferences("feeds", Context.MODE_PRIVATE)
        val home = prefs.getString("home", null)
        val app = Radio.state.value.app
        fun node(tag: String) = ui.onNodeWithTag(tag)
        fun tap(tag: String) = node(tag).performScrollTo().performClick()
        try {
            ui.runOnUiThread { Feeds.setHome(40.4168, -3.7038); Radio.open(AppId.APRS) }
            ui.waitForIdle()
            picture("aprsis_button")
            // By its action, not by a touch: while the receiver is stopped the card of the first steps may lie over the button.
            node("isButton").performSemanticsAction(SemanticsActions.OnClick)
            node("isShow").assertIsOff()
            node("isCall").assertDoesNotExist()
            node("isUpload").assertDoesNotExist()
            picture("aprsis_unanswered")
            tap("isNo")
            node("isUnlicensed").performScrollTo()
            node("isCall").assertDoesNotExist()
            node("isUpload").assertDoesNotExist()
            tap("isShow")
            wait("reading") { state.link == IsLink.READING }
            server.peers.last().send("TEST2>APRS:!4030.00N/00340.00W>test")
            wait("station") { state.targets.size == 1 }
            picture("aprsis_no")
            tap("isYes")
            node("isUpload").assertIsNotEnabled()
            node("isCall").performScrollTo().performTextInput("n0call-10")
            node("isPass").performScrollTo().performTextInput("1234")
            node("isUpload").assertIsNotEnabled()
            node("isCall").performScrollTo()
            picture("aprsis_yes_wrong")
            AprsIs.set { it.copy(passcode = null) }
            tap("isNo")
            tap("isYes")                        // the fields start again from what is kept
            node("isPass").performScrollTo().performTextInput("13023")
            tap("isUpload")
            node("isUpload").assertIsOn()
            node("isPosition").performScrollTo().assertIsOff()
            picture("aprsis_yes")
            node("isDialog").assertExists()
            tap("isNo")
            assertFalse(state.settings.upload)
            tap("isYes")
            node("isUpload").assertIsOff()
        } finally {
            prefs.edit().apply { if (home == null) remove("home") else putString("home", home) }.commit()
            ui.runOnUiThread { Radio.open(app) }
        }
    }
}
