package org.androidsdr.app

import android.os.Looper
import android.util.Xml
import androidx.test.platform.app.InstrumentationRegistry
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.xmlpull.v1.XmlPullParser
import java.io.File
import java.time.Instant
import java.util.Locale
import java.util.concurrent.CopyOnWriteArrayList
import java.util.zip.GZIPInputStream

/** The log of the sondes, on a database of its own, and the exchange with SondeHub, with a network that is not there. Invented sondes over Madrid. */
class SondeDataTest {
    private class Request(val method: String, val url: String, val headers: Map<String, String>, val body: ByteArray?, val main: Boolean)

    private val context = InstrumentationRegistry.getInstrumentation().targetContext
    private val folder = File(context.cacheDir, "sonde_test")
    private val database = "sondes_test.db"
    private val requests = CopyOnWriteArrayList<Request>()
    @Volatile private var reply = HubReply(200, "{}")
    @Volatile private var time = 1_000_000L
    private lateinit var settings: HubSettings
    private val http = SondeHub.http
    private val clock = SondeHub.clock
    private val home = SondeHub.home
    private val heard = SondeHub.heard
    private val now get() = System.currentTimeMillis() / 1000.0

    @Before fun setUp() {
        // The network is replaced before anything is switched on.
        SondeHub.http = { method, url, headers, body ->
            requests.add(Request(method, url, headers, body, Looper.myLooper() == Looper.getMainLooper()))
            reply
        }
        SondeHub.clock = { time }
        SondeHub.home = { 40.4168 to -3.7038 }
        SondeHub.heard = { setOf("TEST0009") }
        SondeHub.init(context)
        SondeLog.init(context)
        settings = SondeHub.state.value.settings
        SondeHub.set { HubSettings() }
        SondeHub.reset()
        context.deleteDatabase(database)
        SondeLog.use(database)
        folder.apply { deleteRecursively(); mkdirs() }
    }

    @After fun tearDown() {
        SondeHub.set { HubSettings() }
        SondeHub.reset()
        SondeHub.set { settings }
        SondeHub.reset()
        SondeHub.http = http
        SondeHub.clock = clock
        SondeHub.home = home
        SondeHub.heard = heard
        SondeLog.use(null)
        context.deleteDatabase(database)
        folder.deleteRecursively()
    }

    private fun sonde(serial: String, type: String = "RS41", t: Double? = now, frame: Int? = 100, alt: Double? = 12345.6) = JSONObject()
        .put("serial", serial).put("type", type).put("subtype", if (type == "RS41") "RS41-SGP" else type).put("freq_hz", 403_000_000).put("t", t ?: JSONObject.NULL)
        .put("frame", frame ?: JSONObject.NULL).put("lat", if (alt == null) JSONObject.NULL else 40.4168).put("lon", if (alt == null) JSONObject.NULL else -3.7038).put("alt_m", alt ?: JSONObject.NULL)
        .put("climb", 5.25).put("speed", 12.5).put("heading", 271.5).put("temp", -40.5).put("humidity", 33.3).put("pressure", 180.25).put("battery", 2.7).put("sats", 9).put("snr_db", 14.5)
        .put("ecc", 0).put("age", 0.5).put("seen", now)

    private fun await(what: String, seconds: Int = 5, ok: () -> Boolean) {
        val end = System.currentTimeMillis() + seconds * 1000
        while (!ok()) {
            assertTrue(what, System.currentTimeMillis() < end)
            Thread.sleep(50)
        }
    }

    /** Lets the waits of SondeHub pass and gives it time to act. */
    private fun pass(seconds: Int) {
        time += seconds * 1000L
        Thread.sleep(1200)
    }

    private fun onMain(what: () -> Unit) = InstrumentationRegistry.getInstrumentation().runOnMainSync(what)

    @Test fun nothingLeavesByDefault() {
        SondeHub.watching(true)
        SondeHub.refresh()
        SondeHub.received(listOf(sonde("TEST0001")), false)
        pass(3600)
        assertTrue(requests.isEmpty())
        // Upload without a name stays off.
        SondeHub.set { it.copy(upload = true) }
        SondeHub.received(listOf(sonde("TEST0001")), false)
        pass(60)
        assertTrue(requests.isEmpty())
    }

    @Test fun uploadsOnlyWhatIsNewAndGood() {
        SondeHub.set { it.copy(upload = true, callsign = "TEST-STATION") }
        SondeHub.received(listOf(sonde("TEST0001")), true)                  // a demonstration or a recording
        pass(60)
        assertTrue(requests.isEmpty())

        val t = now
        val list = listOf(
            sonde("TEST0001", t = t), sonde("DFM-00000001", "DFM", t = t).put("subtype", "DFM-09P"), sonde("M10-TEST0002", "M10", t = t),
            sonde("IMET-403.0", "iMet", t = t), sonde("DFM-X", "DFM", t = t), sonde("TEST0003", t = t).put("sats", 3), sonde("TEST0004", t = t).put("ecc", -1),
            sonde("TEST0005", t = t).put("encrypted", true), sonde("TEST0006", t = t, alt = null), sonde("TEST0007", t = null), sonde("TEST0008", t = t - 200_000),
        )
        onMain { SondeHub.received(list, false) }
        SondeHub.received(list, false)
        pass(5)
        assertTrue("before the batch", requests.isEmpty())
        pass(15)
        await("upload") { requests.size == 1 }
        val r = requests[0]
        assertEquals("PUT", r.method)
        assertEquals("https://api.v2.sondehub.org/sondes/telemetry", r.url)
        assertFalse(r.main)
        val version = context.packageManager.getPackageInfo(context.packageName, 0).versionName
        assertEquals("AndroidSDR-$version", r.headers["User-Agent"])
        assertEquals("application/json", r.headers["Content-Type"])
        assertEquals("gzip", r.headers["Content-Encoding"])
        assertTrue(r.headers["Date"]!!, Regex("\\w{3}, \\d{2} \\w{3} \\d{4} \\d{2}:\\d{2}:\\d{2} GMT").matches(r.headers["Date"]!!))
        val body = JSONArray(GZIPInputStream(r.body!!.inputStream()).bufferedReader().readText()).objects().associateBy { it.getString("serial") }
        assertEquals(setOf("TEST0001", "00000001", "TEST0002"), body.keys)
        val rs = body.getValue("TEST0001")
        for (k in listOf("software_name", "software_version", "uploader_callsign", "time_received", "manufacturer", "type", "serial", "frame", "datetime", "lat", "lon", "alt")) assertTrue(k, rs.has(k))
        assertEquals("AndroidSDR", rs.getString("software_name"))
        assertEquals("TEST-STATION", rs.getString("uploader_callsign"))
        assertEquals("Vaisala", rs.getString("manufacturer"))
        assertEquals("RS41-SGP", rs.getString("subtype"))
        assertEquals(100, rs.getInt("frame"))
        assertEquals(12345.6, rs.getDouble("alt"), 1e-6)
        assertEquals(5.25, rs.getDouble("vel_v"), 1e-6)
        assertEquals(403.0, rs.getDouble("frequency"), 1e-6)
        assertEquals(t, Instant.parse(rs.getString("datetime")).toEpochMilli() / 1000.0, 0.002)
        assertFalse(rs.has("uploader_position"))
        assertEquals("Graw", body.getValue("00000001").getString("manufacturer"))
        assertEquals("DFM09P", body.getValue("00000001").getString("subtype"))
        assertEquals(t.toLong(), body.getValue("00000001").getLong("frame"))
        assertEquals("Meteomodem", body.getValue("TEST0002").getString("manufacturer"))
        await("counted") { SondeHub.state.value.uploaded == 3 }

        SondeHub.received(list, false)                                      // silent sondes are in every list
        pass(30)
        assertEquals(1, requests.size)

        SondeHub.set { it.copy(sharePosition = true) }
        SondeHub.received(listOf(sonde("TEST0001", t = t + 1, frame = 101)), false)
        pass(16)
        await("second") { requests.size == 2 }
        val second = JSONArray(GZIPInputStream(requests[1].body!!.inputStream()).bufferedReader().readText())
        assertEquals(1, second.length())
        assertEquals(40.4168, second.getJSONObject(0).getJSONArray("uploader_position").getDouble(0), 1e-9)
    }

    @Test fun aFailedBatchIsTriedAFewTimesAndDropped() {
        SondeHub.set { it.copy(upload = true, callsign = "TEST-STATION") }
        reply = HubReply(503, "")
        SondeHub.received(listOf(sonde("TEST0001")), false)
        for (i in 1..4) {
            pass(16)
            await("try $i") { requests.size == i }
        }
        pass(60)
        assertEquals(4, requests.size)
        assertEquals(0, SondeHub.state.value.uploaded)
        assertNotNull(SondeHub.state.value.error)
    }

    @Test fun anUnknownApplicationStopsInsisting() {
        SondeHub.set { it.copy(upload = true, callsign = "TEST-STATION") }
        reply = HubReply(202, """{"errors":[{"error_message":"This software is unknown to us!"}],"warnings":[]}""")
        SondeHub.received(listOf(sonde("TEST0001")), false)
        pass(16)
        await("upload") { requests.size == 1 }
        await("error") { SondeHub.state.value.error == context.getString(R.string.hub_error_unknown_software) }
        SondeHub.received(listOf(sonde("TEST0001", t = now + 2, frame = 101)), false)
        pass(60)
        assertEquals(1, requests.size)
        assertEquals(0, SondeHub.state.value.uploaded)
    }

    private fun other(serial: String, type: String, ago: Int, gps: Boolean = false) = JSONObject().put("serial", serial).put("type", type).put("subtype", type).put("lat", 40.9).put("lon", -3.2)
        .put("alt", 2000.5).put("vel_v", -6.5).put("vel_h", 3.0).put("heading", 90).put("temp", 1.5).put("batt", 2.6).put("sats", 8).put("frequency", 404.5).put("uploader_callsign", "TEST-OTHER")
        .put("datetime", Instant.ofEpochMilli(System.currentTimeMillis() - ago * 1000L).toString()).put("ref_datetime", if (gps) "GPS" else "UTC")

    @Test fun asksRarelyAndBacksOff() {
        SondeHub.set { it.copy(show = true) }
        pass(600)
        assertTrue("nobody looks", requests.isEmpty())
        reply = HubReply(429, "")
        onMain { SondeHub.watching(true) }
        await("first") { requests.size == 1 }
        assertEquals("GET", requests[0].method)
        assertEquals("https://api.v2.sondehub.org/sondes?last=3600&lat=40.5&lon=-3.5&distance=340000", requests[0].url)
        assertFalse(requests[0].main)
        pass(121)                                                           // now it waits twice as long
        SondeHub.refresh()
        Thread.sleep(800)
        assertEquals(1, requests.size)
        pass(121)
        await("after 240 s") { requests.size == 2 }
        pass(300)
        assertEquals("then 480 s", 2, requests.size)

        reply = HubReply(200, JSONObject().put("TEST0001", other("TEST0001", "RS41", 60, gps = true)).put("00000002", other("00000002", "DFM", 30))
            .put("TEST0009", other("TEST0009", "RS41", 10)).put("TEST0010", other("TEST0010", "RS41", 4000)).put("odd", 7).put("TEST0011", JSONObject().put("lat", "x")).toString())
        pass(181)
        await("good") { SondeHub.state.value.targets.isNotEmpty() }
        val targets = SondeHub.state.value.targets.associateBy { it.id }
        assertEquals(setOf("TEST0001", "DFM-00000002"), targets.keys)
        val j = targets.getValue("TEST0001").json
        assertTrue(j.getBoolean("hub"))
        assertEquals("RS41", j.getString("type"))
        assertEquals("TEST-OTHER", j.getString("uploader"))
        assertEquals(404_500_000, j.getInt("freq_hz"))
        assertEquals(2000.5, j.getDouble("alt_m"), 1e-6)
        assertEquals(-6.5, j.getDouble("climb"), 1e-6)
        assertEquals(2.6, j.getDouble("battery"), 1e-6)
        assertEquals("GPS time is 18 s ahead", 78.0, j.getDouble("age"), 5.0)
        assertEquals(68.0, j.getDouble("distance_km"), 3.0)
        assertNull(SondeHub.state.value.error)
        val count = requests.size
        pass(20)
        SondeHub.refresh()
        Thread.sleep(800)
        assertEquals("not before 30 s", count, requests.size)
        pass(11)
        SondeHub.refresh()
        await("refresh") { requests.size == count + 1 }

        SondeHub.received(listOf(sonde("TEST0001")), false)                 // now heard here
        assertEquals(listOf("DFM-00000002"), SondeHub.state.value.targets.map { it.id })
        for (odd in listOf("[1]", "nonsense", "{\"a\":{\"type\":\"RS41\",\"datetime\":\"never\"}}")) {
            reply = HubReply(200, odd)
            val before = requests.size
            pass(121)
            await("odd $odd") { requests.size > before }
        }
        SondeHub.watching(false)
        val last = requests.size
        pass(4000)
        assertEquals(last, requests.size)
    }

    @Test fun downloadsAFlightWithoutReplacingWhatWasReceived() {
        val start = (now - 20_000).toLong().toDouble()
        SondeLog.received(listOf(sonde("DFM-00000003", "DFM", t = start + 100, alt = 5000.0)), false)
        val history = JSONArray()
        for (i in 0 until 12_000) history.put(JSONObject().put("type", "DFM").put("frequency", 404.5).put("datetime", Instant.ofEpochMilli(((start + i) * 1000).toLong()).toString())
            .put("lat", 40.5).put("lon", -3.5).put("alt", i.toDouble()).put("frame", (start + i).toLong()))
        reply = HubReply(200, history.toString())
        assertTrue(runBlocking { withContext(Dispatchers.Main) { SondeHub.flight("DFM-00000003") } })
        assertEquals("https://api.v2.sondehub.org/sonde/00000003", requests.last().url)
        assertFalse(requests.last().main)
        val samples = SondeLog.samples("DFM-00000003")
        assertTrue("${samples.size}", samples.size in 4000..5001)
        assertEquals(5000.0, samples.first { it.t == start + 100 }.alt!!, 0.0)
        assertEquals(11_999.0, samples.last().alt!!, 0.0)
        val f = SondeLog.flights.value.single()
        assertTrue(f.mine)
        assertEquals(404.5e6, f.freq!!, 1.0)
        assertEquals(samples.size, f.samples)
        reply = HubReply(200, "[]")
        assertFalse(runBlocking { SondeHub.flight("TEST0001") })
        reply = HubReply(500, "")
        assertFalse(runBlocking { SondeHub.flight("TEST0001") })
        reply = HubReply(200, "{\"not\":\"a list\"}")
        assertFalse(runBlocking { SondeHub.flight("TEST0001") })
    }

    @Test fun keepsEachReadingOnce() {
        val t = (now - 1000).toLong().toDouble()
        var spent = 0L
        onMain {
            val began = System.nanoTime()
            repeat(20) { SondeLog.received(listOf(sonde("TEST0001", t = t, frame = 1), sonde("TEST0002", t = null, frame = 7, alt = null)), false) }
            spent = (System.nanoTime() - began) / 1_000_000
        }
        assertTrue("$spent ms in the main thread", spent < 200)
        assertEquals(1, SondeLog.samples("TEST0001").size)
        val blind = SondeLog.samples("TEST0002").single()
        assertNull(blind.lat)
        assertEquals(-40.5, blind.temp!!, 0.0)
        assertEquals(now, blind.t, 30.0)
        // A later frame with the time of the last fix: it has no position of its own.
        SondeLog.received(listOf(sonde("TEST0001", t = t, frame = 2).put("seen", now + 5)), false)
        val two = SondeLog.samples("TEST0001")
        assertEquals(2, two.size)
        assertNull(two[1].lat)
        assertTrue(two[1].t > t)
        // The demonstration does not get into a real flight, and gives way to it.
        SondeLog.received(listOf(sonde("TEST0001", t = t + 9, frame = 3)), true)
        assertEquals(2, SondeLog.samples("TEST0001").size)
        SondeLog.received(listOf(sonde("TEST0003", t = t, frame = 1)), true)
        SondeLog.samples("TEST0003")
        assertTrue(SondeLog.flights.value.single { it.serial == "TEST0003" }.demo)
        SondeLog.received(listOf(sonde("TEST0003", t = t + 2, frame = 2)), false)
        assertEquals(t + 2, SondeLog.samples("TEST0003").single().t, 0.001)
        assertFalse(SondeLog.flights.value.single { it.serial == "TEST0003" }.demo)
        // What the decoder remembers of the way fills the start of a new flight.
        val track = JSONArray().put(JSONArray().put(t - 20).put(40.4).put(-3.7).put(900)).put(JSONArray().put(t).put(40.41).put(-3.7).put(1000))
        SondeLog.received(listOf(sonde("TEST0004", t = t, alt = 1000.0).put("track", track)), false)
        assertEquals(listOf(900.0, 1000.0), SondeLog.samples("TEST0004").map { it.alt })
        SondeLog.delete("TEST0004")
        SondeLog.received(listOf(sonde("TEST0004", t = t + 1, frame = 101, alt = 1005.0).put("track", track)), false)
        assertEquals("deleted stays deleted", listOf(1005.0), SondeLog.samples("TEST0004").map { it.alt })
    }

    @Test fun theOldestGoFirst() {
        SondeLog.use(database, flightLimit = 3)
        for (i in 1..5) {
            SondeLog.received(listOf(sonde("TEST000$i")), false)
            SondeLog.samples("TEST000$i")
            Thread.sleep(5)
        }
        assertEquals(setOf("TEST0003", "TEST0004", "TEST0005"), SondeLog.flights.value.map { it.serial }.toSet())
        assertTrue(SondeLog.samples("TEST0001").isEmpty())
        SondeLog.use(database, byteLimit = 100_000)
        for (i in 1..6) {
            SondeLog.downloaded("TEST001$i", "RS41", null, List(500) { Sample(1000.0 * i + it, 40.4, -3.7, 100.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 9, it.toLong(), 1.0) })
            SondeLog.samples("TEST001$i")
            Thread.sleep(5)
        }
        val left = SondeLog.flights.value.map { it.serial }
        assertTrue("$left", "TEST0016" in left && "TEST0011" !in left && left.size < 6)
    }

    /** Parses the whole document; the elements with their attributes, and the text inside each kind. */
    private fun parse(file: File): Pair<List<Pair<String, Map<String, String>>>, Map<String, List<String>>> {
        val elements = ArrayList<Pair<String, Map<String, String>>>()
        val texts = HashMap<String, ArrayList<String>>()
        file.inputStream().use { input ->
            val p = Xml.newPullParser()
            p.setInput(input, "UTF-8")
            var name = ""
            while (p.next() != XmlPullParser.END_DOCUMENT) {
                if (p.eventType == XmlPullParser.START_TAG) {
                    name = p.name
                    elements.add(name to (0 until p.attributeCount).associate { p.getAttributeName(it) to p.getAttributeValue(it) })
                } else if (p.eventType == XmlPullParser.TEXT && !p.isWhitespace) {
                    texts.getOrPut(name) { ArrayList() }.add(p.text.trim())
                }
            }
        }
        return elements to texts
    }

    @Test fun writesTheThreeFiles() {
        val t = 1_750_000_000.0
        val serial = "TEST<&>\"1"
        for ((i, alt) in listOf(1000.0, 30_000.5, 20_000.0).withIndex()) SondeLog.received(listOf(sonde(serial, t = t + i * 10, frame = i, alt = alt)), false)
        SondeLog.received(listOf(sonde("TEST0002", t = t, alt = null).put("temp", JSONObject.NULL)), false)
        val old = Locale.getDefault()
        try {
            Locale.setDefault(Locale.forLanguageTag("es-ES"))
            for (s in listOf(serial, "TEST0002")) for (f in FlightFile.entries) SondeLog.write(s, f, File(folder, "${if (s == serial) "a" else "b"}.${f.extension}"))
        } finally {
            Locale.setDefault(old)
        }
        val csv = File(folder, "a.csv").readLines()
        assertEquals(4, csv.size)
        val columns = csv[0].split(",")
        val row = columns.zip(csv[2].split(",")).toMap()
        assertEquals(columns.size, csv[2].split(",").size)
        assertEquals(Instant.ofEpochSecond(t.toLong() + 10).toString(), row["time"])
        assertEquals("30000.5", row["altitude_m"])
        assertEquals("40.416800", row["latitude_deg"])
        assertEquals("5.25", row["climb_m_s"])
        assertEquals("-40.5", row["temperature_c"])
        assertEquals("33.3", row["humidity_percent"])
        assertEquals("180.25", row["pressure_hpa"])
        val blind = columns.zip(File(folder, "b.csv").readLines()[1].split(",")).toMap()
        assertEquals("", blind["latitude_deg"])
        assertEquals("", blind["temperature_c"])

        val (gpx, gpxText) = parse(File(folder, "a.gpx"))
        assertEquals("1.1", gpx.first { it.first == "gpx" }.second["version"])
        assertEquals(3, gpx.count { it.first == "trkpt" })
        assertEquals("-3.703800", gpx.first { it.first == "trkpt" }.second["lon"])
        assertEquals(listOf("1000.0", "30000.5", "20000.0"), gpxText["ele"])
        assertEquals(3, gpxText["time"]!!.size)
        assertEquals("RS41 $serial", gpxText["name"]!!.first())

        val (kml, kmlText) = parse(File(folder, "a.kml"))
        assertEquals(4, kml.count { it.first == "Placemark" })
        assertTrue(kmlText["altitudeMode"]!!.all { it == "absolute" })
        assertTrue(kmlText["name"]!!.containsAll(listOf("Start", "Burst", "Last point")))
        val way = kmlText["coordinates"]!!
        assertEquals(3, way[0].lines().size)
        assertEquals("-3.703800,40.416800,30000.5", way[2])

        assertEquals(0, parse(File(folder, "b.gpx")).first.count { it.first == "trkpt" })
        assertEquals(0, parse(File(folder, "b.kml")).first.count { it.first == "Placemark" })
    }
}
