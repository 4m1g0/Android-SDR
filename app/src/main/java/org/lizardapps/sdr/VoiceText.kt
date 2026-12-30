package org.lizardapps.sdr

import android.content.res.Resources
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.update
import org.json.JSONObject
import java.util.Locale

/** What the TETRA and DMR decoders write: the calls go to [Calls], the texts and the signalling to the state of the screen. */
object VoiceText {
    private const val MAX_EVENTS = 300
    private const val MAX_MESSAGES = 200
    private const val EVERYONE = "16777215"
    private var serial = 0L

    fun update(app: AppId, m: JSONObject, state: MutableStateFlow<VoiceState>) {
        when (m.getString("type")) {
            "state" -> state.update { it.copy(status = m) }
            "call", "recording" -> Calls.message(app, m, hearing(state.value.status))
            "message" -> {
                val to = (if (m.optBoolean("group")) "TG " else "") + m.optString("dst")
                message(state, VoiceEvent(serial++, "${m.get("id")} ${m.get("t")}", time(m), "S${m.optInt("slot")}  ${m.optString("src")} → $to${times(m)}\n${m.optString("text")}"))
            }
            "event" -> {
                val kind = m.text("kind") ?: m.text("event") ?: ""
                if (kind == "sds" && m.text("sds_text") != null) return message(state, VoiceEvent(serial++, null, time(m), m.optString("text")))
                if (kind == "carrier" && m.has("frequency")) state.update { it.copy(carriers = (it.carriers + m.getLong("frequency")).distinct().sorted()) }
                val text = if (app == AppId.DMR) "S${m.optInt("slot")}  " + listOfNotNull(m.text("name"), m.text("text")).joinToString(": ") + times(m) else m.optString("text")
                val e = VoiceEvent(serial++, if (app == AppId.DMR) "${m.get("id")} ${m.get("t")}" else null, (m.double("t_last") ?: m.optDouble("t", 0.0)).times(1000).toLong(), text)
                state.update { it.copy(events = put(it.events, e, MAX_EVENTS)) }
            }
        }
    }

    /** The slot being heard, 0 = none. */
    fun hearing(status: JSONObject?) = status?.optJSONObject("listen")?.optInt("hearing") ?: status?.optInt("listening") ?: 0

    private fun time(m: JSONObject) = (m.optDouble("t", 0.0) * 1000).toLong()
    private fun times(m: JSONObject) = m.optInt("n", 1).let { if (it > 1) "  ×$it" else "" }
    private fun message(state: MutableStateFlow<VoiceState>, e: VoiceEvent) = state.update { it.copy(messages = put(it.messages, e, MAX_MESSAGES)) }

    /** A repeated one changes in its place. */
    private fun put(list: List<VoiceEvent>, e: VoiceEvent, max: Int): List<VoiceEvent> {
        val at = if (e.key == null) -1 else list.indexOfFirst { it.key == e.key }
        return if (at >= 0) list.toMutableList().also { it[at] = e.copy(id = it[at].id) } else (listOf(e) + list).take(max)
    }

    fun from(r: Resources, c: Call, b: CallBook) = b.radio(c.app, c.src)?.let { "$it (${c.src})" } ?: c.src ?: r.getString(R.string.call_unknown_radio)

    fun to(r: Resources, c: Call, b: CallBook): String {
        val dst = c.dst ?: return r.getString(R.string.call_unknown_radio)
        if (dst == EVERYONE) return r.getString(R.string.call_everyone)
        return if (c.group) "TG " + (b.group(c.app, dst)?.let { "$dst $it" } ?: dst) else b.radio(c.app, dst)?.let { "$it ($dst)" } ?: dst
    }

    fun duration(s: Double): String = if (s < 60) String.format(Locale.US, "%.1f s", s) else String.format(Locale.US, "%d:%02d", s.toInt() / 60, s.toInt() % 60)
}
