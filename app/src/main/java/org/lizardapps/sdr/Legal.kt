package org.lizardapps.sdr

import android.content.Context
import android.content.SharedPreferences
import androidx.core.content.edit
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow

/** The notice about what may be listened to. No receiver is opened before the user has accepted it, once. */
object Legal {
    private const val VERSION = 1                       // a higher one asks again: only if the text changes in substance
    private lateinit var prefs: SharedPreferences
    private val _accepted = MutableStateFlow(false)
    val accepted = _accepted.asStateFlow()

    /** Set by the runner of the tests, so that they neither stop at the notice nor accept it in the name of the user. */
    @Volatile var testing = false

    fun init(c: Context) {
        prefs = c.getSharedPreferences("legal", Context.MODE_PRIVATE)
        _accepted.value = testing || prefs.getInt("accepted", 0) >= VERSION
    }

    fun accept() {
        prefs.edit { putInt("accepted", VERSION); putLong("time", System.currentTimeMillis()) }
        _accepted.value = true
    }
}
