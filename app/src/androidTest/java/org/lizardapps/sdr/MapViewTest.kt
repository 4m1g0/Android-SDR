package org.lizardapps.sdr

import android.graphics.Bitmap
import android.graphics.Canvas
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import androidx.test.platform.app.InstrumentationRegistry
import org.lizardapps.sdr.ui.MapView
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Test

/** The map on its own: needs neither the screen on nor a receiver. */
class MapViewTest {
    private val test = InstrumentationRegistry.getInstrumentation()
    private var asked = 0
    private var tapped = 0
    private lateinit var map: MapView

    private fun create(id: AppId, list: List<Target>) = test.runOnMainSync {
        map = MapView(test.targetContext).apply { app = id; onLongPress = { _, _ -> asked++ }; onSelect = { tapped++ } }
        FrameLayout(test.targetContext).addView(map)
        map.measure(View.MeasureSpec.makeMeasureSpec(1200, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(900, View.MeasureSpec.EXACTLY))
        map.layout(0, 0, 1200, 900)
        map.targets = list
    }

    private fun touch(start: Long, action: Int, vararg p: Float) = test.runOnMainSync {
        val n = p.size / 2
        val ids = Array(n) { MotionEvent.PointerProperties().apply { id = it; toolType = MotionEvent.TOOL_TYPE_FINGER } }
        val at = Array(n) { MotionEvent.PointerCoords().apply { x = p[2 * it]; y = p[2 * it + 1]; pressure = 1f; size = 1f } }
        val e = MotionEvent.obtain(start, SystemClock.uptimeMillis(), action, n, ids, at, 0, 0, 1f, 1f, 0, 0, 0, 0)
        map.dispatchTouchEvent(e)
        e.recycle()
    }

    private val second = 1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT

    @Test fun aPinchIsNotALongPress() {
        create(AppId.ADSB, emptyList())
        val t = SystemClock.uptimeMillis()
        touch(t, MotionEvent.ACTION_DOWN, 500f, 400f)
        touch(t, MotionEvent.ACTION_POINTER_DOWN or second, 500f, 400f, 700f, 500f)
        for (i in 1..8) {
            touch(t, MotionEvent.ACTION_MOVE, 500f - 20 * i, 400f, 700f + 20 * i, 500f)
            SystemClock.sleep(100)
        }
        touch(t, MotionEvent.ACTION_POINTER_UP or second, 340f, 400f, 860f, 500f)
        SystemClock.sleep(700)                          // the last finger rests for a while
        touch(t, MotionEvent.ACTION_UP, 340f, 400f)
        SystemClock.sleep(600)
        assertEquals(0, asked)
        assertEquals(0, tapped)

        val u = SystemClock.uptimeMillis()              // a real one still works, and a tap too
        touch(u, MotionEvent.ACTION_DOWN, 500f, 400f)
        SystemClock.sleep(800)
        touch(u, MotionEvent.ACTION_UP, 500f, 400f)
        assertEquals(1, asked)
        val v = SystemClock.uptimeMillis()
        touch(v, MotionEvent.ACTION_DOWN, 500f, 400f)
        touch(v, MotionEvent.ACTION_UP, 500f, 400f)
        assertEquals(1, tapped)
    }

    private fun assertNear(want: Pair<Double, Double>, x: Float, y: Float) = map.position(x, y).let {
        assertEquals(want.first, it.first, 0.02)
        assertEquals(want.second, it.second, 0.02)
    }

    @Test fun theMapStaysUnderBothFingers() {
        create(AppId.ADSB, emptyList())
        val a = map.position(400f, 400f)
        val t = SystemClock.uptimeMillis()
        touch(t, MotionEvent.ACTION_DOWN, 400f, 400f)
        touch(t, MotionEvent.ACTION_POINTER_DOWN or second, 400f, 400f, 600f, 400f)
        val c = map.position(600f, 400f)
        for (i in 1..20) touch(t, MotionEvent.ACTION_MOVE, 400f + 5 * i, 400f + 6 * i, 600f + 15 * i, 400f + 6 * i)
        assertNear(a, 500f, 520f)                       // moved and zoomed at once
        assertNear(c, 900f, 520f)
        touch(t, MotionEvent.ACTION_POINTER_UP or second, 500f, 520f, 900f, 520f)
        assertNear(a, 500f, 520f)                       // no jump when a finger goes, and the other one goes on
        touch(t, MotionEvent.ACTION_MOVE, 300f, 220f)
        assertNear(a, 300f, 220f)
        touch(t, MotionEvent.ACTION_UP, 300f, 220f)
        assertEquals(0, tapped + asked)
    }

    private fun target(id: Int, lat: Double, lon: Double, course: Double?, json: String) = JSONObject(json).let { Target("$id", it.optString("name"), lat, lon, course, it, emptyList()) }

    /** Leaves pictures in the files folder, to look at them. */
    @Test fun drawsEverySymbol() {
        val planes = listOf("A1" to 3000, "A3" to 12000, "A5" to 38000, "A7" to 1500, "C1" to 0, "" to 24000).mapIndexed { i, (c, alt) ->
            target(i, 40.0 + 0.2 * (i / 3), -4.0 + 0.3 * (i % 3), if (c == "") null else 40.0 * i, """{"name":"cat $c","category":"$c","alt_baro":$alt}""") }
        val ships = listOf(""""kind":"ship","ship_type":60,"heading":30,"length":250""", """"kind":"ship","ship_type":70,"heading":120""", """"kind":"ship","ship_type":80,"heading":200""",
            """"kind":"ship","ship_type":30,"heading":300,"length":20""", """"kind":"ship","class":"B","ship_type":36""", """"kind":"base"""", """"kind":"aton"""",
            """"kind":"mob"""", """"kind":"aircraft","heading":80""", """"kind":"ship","ship_type":70,"heading":0,"age":900""").mapIndexed { i, j ->
            target(i, 36.0 + 0.2 * (i / 4), -5.0 + 0.3 * (i % 4), null, """{"name":"n$i",$j}""") }
        for ((id, list) in listOf(AppId.ADSB to planes, AppId.AIS to ships)) {
            create(id, list)
            val b = Bitmap.createBitmap(1200, 900, Bitmap.Config.ARGB_8888)
            for (pass in 1..2) test.runOnMainSync { map.selected = "1"; map.draw(Canvas(b)) }
            test.targetContext.filesDir.resolve("map_$id.png").outputStream().use { b.compress(Bitmap.CompressFormat.PNG, 100, it) }
        }
    }
}
