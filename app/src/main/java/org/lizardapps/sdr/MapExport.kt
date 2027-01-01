package org.lizardapps.sdr

import java.time.Instant
import org.json.JSONObject

/** What a map shows, as files for other programs. */
object MapExport {
    /** A field as CSV. The texts arrive by radio: one that a spreadsheet would read as a formula is kept as text. */
    private fun field(v: String): String {
        val safe = if (v.isNotEmpty() && v[0] in "=+-@\t\r" && v.toDoubleOrNull() == null) "'$v" else v
        return if (safe.any { it == ',' || it == '"' || it == '\n' || it == '\r' }) "\"" + safe.replace("\"", "\"\"") + "\"" else safe
    }

    private fun table(columns: List<String>, rows: List<List<String>>) = (listOf(columns) + rows).joinToString("") { r -> r.joinToString(",") { field(it) } + "\r\n" }

    /** One row for each target, one column for each value that any of them has. Lists (the way they went) are left out. */
    fun csv(targets: List<Target>): String {
        val columns = targets.flatMapTo(LinkedHashSet()) { t -> t.json.keys().asSequence().filter { t.json.optJSONArray(it) == null }.toList() }.toList()
        return table(columns, targets.map { t -> columns.map { if (t.json.isNull(it)) "" else t.json.optString(it) } })
    }

    fun packetsCsv(packets: List<Packet>): String {
        val columns = packets.firstOrNull()?.details?.map { it.first }.orEmpty()
        return table(listOf("Time") + columns, packets.map { p -> listOf(Instant.ofEpochMilli(p.time).toString()) + p.details.map { it.second } })
    }

    private fun xml(s: String) = s.filter { it >= ' ' }.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")

    /** The targets that have a position, for Google Earth and other map programs. */
    fun kml(targets: List<Target>): String = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<kml xmlns=\"http://www.opengis.net/kml/2.2\"><Document>\n" +
        targets.filter { it.lat != null && it.lon != null }.joinToString("") { t ->
            "<Placemark><name>${xml(t.name)}</name><description>${xml(t.json.text("comment") ?: "")}</description>" +
                "<Point><coordinates>${t.lon},${t.lat}</coordinates></Point></Placemark>\n"
        } + "</Document></kml>\n"

    private val sentences = ArrayDeque<String>()

    /** Keeps the last NMEA sentences that the AIS decoder made. */
    @Synchronized fun heard(message: JSONObject) {
        val a = message.optJSONArray("nmea") ?: return
        for (i in 0 until a.length()) sentences.addLast(a.optString(i))
        while (sentences.size > 2000) sentences.removeFirst()
    }

    @Synchronized fun nmea() = sentences.joinToString("") { "$it\r\n" }
}
