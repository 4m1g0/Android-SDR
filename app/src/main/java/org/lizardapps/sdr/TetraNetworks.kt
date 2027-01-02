package org.lizardapps.sdr

import android.content.SharedPreferences
import androidx.core.content.edit
import org.json.JSONObject

/** The encryption algorithm of each TETRA network, remembered: a network says it only now and then, in some registration messages. */
object TetraNetworks {
    private const val KEY = "tetra_networks"
    private const val MAX = 300
    private const val AGAIN = 3600.0               // s: the time it was last seen is not saved more often
    private val FIELDS = listOf("ksg", "algorithm", "security_class", "key_number", "ksg_time")

    /** Learns from the state [m] of the decoder, or completes it with what is known of its network. In direct mode every transmission says it. */
    fun recall(m: JSONObject, prefs: SharedPreferences) {
        if (m.text("mode") != "TMO" || m.isNull("mcc") || m.isNull("mnc")) return
        val name = "${m.getInt("mcc")}-${m.getInt("mnc")}"
        val known = runCatching { JSONObject(prefs.getString(KEY, null) ?: "{}") }.getOrDefault(JSONObject())
        val old = known.optJSONObject(name)
        if (m.isNull("ksg")) {
            if (old != null) for (k in FIELDS) if (m.isNull(k) && !old.isNull(k)) m.put(k, old.get(k))
            return
        }
        val time = m.optDouble("ksg_time", 0.0)
        if (old != null && old.optInt("ksg", -1) == m.getInt("ksg") && time - old.optDouble("ksg_time", 0.0) < AGAIN) return
        known.put(name, JSONObject().apply { for (k in FIELDS) if (!m.isNull(k)) put(k, m.get(k)) })
        while (known.length() > MAX) known.remove(known.keys().asSequence().minBy { known.getJSONObject(it).optDouble("ksg_time", 0.0) })
        prefs.edit { putString(KEY, known.toString()) }
    }
}
