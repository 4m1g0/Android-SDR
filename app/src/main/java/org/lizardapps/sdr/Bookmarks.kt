package org.lizardapps.sdr

import android.content.Context
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.edit
import org.json.JSONArray
import org.json.JSONObject

data class Bookmark(val name: String, val freq: Double, val mode: Mode, val bandwidth: Int)

/** Stations and channels of the radio that the user has saved. */
object Bookmarks {
    var list by mutableStateOf(emptyList<Bookmark>())
        private set
    private var loaded = false

    private fun prefs(c: Context) = c.getSharedPreferences("bookmarks", Context.MODE_PRIVATE)

    fun load(c: Context) {
        if (loaded) return
        loaded = true
        list = runCatching {
            val a = JSONArray(prefs(c).getString("list", "[]"))
            List(a.length()) { a.getJSONObject(it).run { Bookmark(getString("name"), getDouble("freq"), Mode.valueOf(getString("mode")), getInt("bandwidth")) } }
        }.getOrDefault(emptyList())
    }

    /** Saves [b] in the place of [old], or deletes [old] if [b] is null. */
    fun put(c: Context, b: Bookmark?, old: Bookmark? = b) {
        list = (list.filter { it != old && (b == null || it.freq != b.freq || it.mode != b.mode) } + listOfNotNull(b)).sortedBy { it.freq }
        val a = JSONArray(list.map { JSONObject().put("name", it.name).put("freq", it.freq).put("mode", it.mode.name).put("bandwidth", it.bandwidth) })
        prefs(c).edit { putString("list", a.toString()) }
    }
}
