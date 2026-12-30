package org.lizardapps.sdr.ui

import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import org.lizardapps.sdr.AppId
import org.lizardapps.sdr.Target
import org.lizardapps.sdr.double
import org.lizardapps.sdr.text

private fun shape(vararg p: Float) = Path().apply {
    moveTo(p[0], p[1])
    for (i in 2 until p.size step 2) lineTo(p[i], p[i + 1])
    close()
}

private fun union(vararg parts: Path) = Path().apply { for (p in parts) op(p, Path.Op.UNION) }

/** Symbols of the map, about 22 units high and pointing up; the plane, ship, station and mark are those of web-sdr. */
enum class Icon(val path: Path, val turns: Boolean) {
    PLANE(shape(0f, -11f, 1.8f, -6f, 1.6f, -2f, 10f, 3f, 10f, 5.2f, 1.4f, 2.6f, 1.2f, 7f, 4f, 9.2f, 4f, 10.6f, 0f, 9.6f, -4f, 10.6f, -4f, 9.2f, -1.2f, 7f,
        -1.4f, 2.6f, -10f, 5.2f, -10f, 3f, -1.6f, -2f, -1.8f, -6f), true),
    HELICOPTER(union(
        Path().apply { addOval(-3.4f, -7f, 3.4f, 4f, Path.Direction.CW) },
        shape(-1f, 3f, 1f, 3f, 0.8f, 10f, -0.8f, 10f), shape(-3f, 8f, 3f, 8f, 3f, 9.6f, -3f, 9.6f),
        shape(-8.3f, -9.3f, -7.3f, -10.3f, 8.3f, 5.3f, 7.3f, 6.3f), shape(7.3f, -10.3f, 8.3f, -9.3f, -7.3f, 6.3f, -8.3f, 5.3f),       // the rotor
    ), true),
    SHIP(Path().apply { moveTo(0f, -12f); quadTo(5f, -6f, 5f, 0f); lineTo(4.4f, 10f); lineTo(-4.4f, 10f); lineTo(-5f, 0f); quadTo(-5f, -6f, 0f, -12f); close() }, true),
    MARK(shape(0f, -6.5f, 6.5f, 0f, 0f, 6.5f, -6.5f, 0f), false),
    STATION(shape(0f, -9f, 8f, -1f, 5.5f, -1f, 5.5f, 7f, -5.5f, 7f, -5.5f, -1f, -8f, -1f), false),
    BALLOON(union(Path().apply { addOval(-7f, -12f, 7f, 3f, Path.Direction.CW) }, shape(-1.5f, 2f, 1.5f, 2f, 0f, 6f), shape(-3f, 6f, 3f, 6f, 3f, 11f, -3f, 11f)), false),
    ALARM(Path().apply { addCircle(0f, 0f, 9f, Path.Direction.CW) }, false),
    DOT(Path().apply { addCircle(0f, 0f, 5f, Path.Direction.CW) }, false),
}

/** How a target is drawn. [heading] is null if it is not known: then a plane points north, smaller, and a ship is a diamond. */
class Look(val icon: Icon, val color: Int, val heading: Float? = null, val scale: Float = 1f, val old: Boolean = false)

private const val RED = 0xFFFF3D3D.toInt()
private const val GREY = 0xFF9AA7B8.toInt()

fun look(app: AppId, t: Target): Look = when (app) {
    AppId.AIS -> ship(t)
    AppId.APRS -> station(t)
    AppId.SONDE -> sonde(t)
    else -> aircraft(t)
}

private fun sonde(t: Target): Look {
    val mark = t.json.text("mark")
    if (mark != null) return Look(Icon.MARK, if (mark == "burst") 0xFFFFE04D.toInt() else RED)
    val color = when (t.json.text("phase")) { "ascent" -> 0xFF3DDC97; "descent" -> 0xFFFF9F43; "landed" -> 0xFFC9D4E3; else -> 0xFF4CC2FF }.toInt()
    return Look(Icon.BALLOON, color, old = (t.json.double("age") ?: 0.0) > 60)
}

/** The second character of an APRS symbol says what it is, in its main table. */
private fun station(t: Target): Look {
    val symbol = t.json.text("symbol").orEmpty()
    val course = t.course?.takeIf { (t.json.double("speed") ?: 0.0) > 1 }?.toFloat()
    val old = (t.json.double("age_pos") ?: 0.0) > 1800
    return when (if (symbol.length == 2) symbol[1] else ' ') {
        '\'', '^' -> Look(Icon.PLANE, 0xFFFF9F43.toInt(), course, old = old)
        'X' -> Look(Icon.HELICOPTER, 0xFFFF9F43.toInt(), course, old = old)
        's', 'Y' -> Look(if (course == null) Icon.MARK else Icon.SHIP, 0xFF4CC2FF.toInt(), course, old = old)
        'O' -> Look(Icon.BALLOON, 0xFF3DDC97.toInt(), old = old)
        '_' -> Look(Icon.DOT, 0xFF5FD4D0.toInt(), old = old)                               // weather
        '-', '#', '&', 'r', 'n' -> Look(Icon.STATION, 0xFFC9D4E3.toInt(), old = old)       // houses, digipeaters, gateways
        '!' -> Look(Icon.ALARM, RED, old = old)
        else -> Look(Icon.MARK, if (course == null) 0xFFE8E84A.toInt() else 0xFF3DDC97.toInt(), old = old)
    }
}

private fun aircraft(t: Target): Look {
    val category = t.json.text("category").orEmpty()
    val color = when {
        (t.json.text("emergency") ?: "none") != "none" -> RED
        t.json.optBoolean("surface") -> 0xFFC9D4E3.toInt()
        // from orange on the ground to violet at 40,000 ft
        else -> t.json.double("alt_baro")?.let { Color.HSVToColor(floatArrayOf(25f + (it.toFloat() / 40000f).coerceIn(0f, 1f) * 250f, 0.75f, 1f)) } ?: GREY
    }
    val scale = when (category) { "A1", "B1", "B4", "B6" -> 0.75f; "A2" -> 0.9f; "A4", "A5" -> 1.3f; else -> 1.05f }
    val icon = when { category == "A7" -> Icon.HELICOPTER; category.startsWith("C") -> Icon.MARK; else -> Icon.PLANE }
    return Look(icon, color, t.course?.toFloat(), if (t.course == null) scale * 0.8f else scale, (t.json.double("seen_pos") ?: 0.0) > 30)
}

private fun ship(t: Target): Look {
    val kind = t.json.text("kind") ?: "ship"
    val age = t.json.double("age") ?: 0.0
    val old = age > if (t.json.text("class") == "B" || kind == "aton") 400 else 200
    val heading = t.json.double("heading") ?: t.json.double("course").takeIf { (t.json.double("speed") ?: 0.0) > 0.5 }
    return when (kind) {
        "sart", "mob", "epirb" -> Look(Icon.ALARM, RED)
        "base" -> Look(Icon.STATION, 0xFFC9D4E3.toInt(), old = old)
        "aton" -> Look(Icon.MARK, 0xFFE8E84A.toInt(), old = old)
        "aircraft" -> Look(Icon.PLANE, 0xFFFF9F43.toInt(), heading?.toFloat(), old = old)
        else -> {
            val length = t.json.double("length") ?: 0.0
            Look(if (heading == null) Icon.MARK else Icon.SHIP, shipColor(t.json.double("ship_type")?.toInt()), heading?.toFloat(),
                if (heading == null) 1f else if (length > 180) 1.25f else if (length in 1.0..25.0) 0.8f else 1f, old)
        }
    }
}

/** Passenger, cargo, tanker, fishing, high speed, pleasure, special and other, with the colours of web-sdr. */
private fun shipColor(type: Int?) = when (type) {
    in 60..69 -> 0xFF4CC2FF
    in 70..79 -> 0xFF3DDC97
    in 80..89 -> 0xFFFF8A70
    30 -> 0xFFFFB84D
    in 20..29, in 40..49 -> 0xFFE8E84A
    36, 37 -> 0xFFD58CFF
    in 31..59 -> 0xFF5FD4D0
    else -> 0xFF9AA7B8
}.toInt()

/** Draws symbols. One for each view: it keeps its brushes. */
class IconPainter(private val density: Float) {
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; color = 0xFF0B0F14.toInt(); strokeWidth = 1.2f; strokeJoin = Paint.Join.ROUND }
    private val white = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; color = Color.WHITE; strokeWidth = 1.8f }

    fun draw(canvas: Canvas, x: Float, y: Float, look: Look, selected: Boolean) {
        val alpha = if (look.old && !selected) 100 else 255
        fill.color = look.color
        fill.alpha = alpha
        edge.alpha = alpha
        canvas.save()
        canvas.translate(x, y)
        canvas.scale(density * 1.1f, density * 1.1f)
        if (selected) canvas.drawCircle(0f, 0f, 15f, white)
        canvas.scale(look.scale, look.scale)
        if (look.icon.turns && look.heading != null) canvas.rotate(look.heading)
        canvas.drawPath(look.icon.path, fill)
        canvas.drawPath(look.icon.path, edge)
        if (look.icon == Icon.ALARM) {
            canvas.drawLine(-4f, -4f, 4f, 4f, white)
            canvas.drawLine(4f, -4f, -4f, 4f, white)
        }
        canvas.restore()
    }
}
