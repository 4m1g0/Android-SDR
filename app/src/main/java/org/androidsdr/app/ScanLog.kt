package org.androidsdr.app

import android.content.ContentValues
import android.content.Context
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import java.io.File

data class Recording(val id: Long, val time: Long, val freq: Long, val label: String, val mode: String, val seconds: Double, val snr: Double, val ctcss: Double?, val path: String)

/** Transmissions recorded by the scanner. The oldest ones go when there are more than [MAX_ROWS] or [MAX_BYTES]. */
class ScanLog(context: Context) : SQLiteOpenHelper(context, "scanner.db", null, 1) {
    val dir = File(context.filesDir, "scanner").apply { mkdirs() }

    override fun onCreate(db: SQLiteDatabase) =
        db.execSQL("CREATE TABLE tx (id INTEGER PRIMARY KEY, time INTEGER, freq INTEGER, label TEXT, mode TEXT, seconds REAL, snr REAL, ctcss REAL, path TEXT)")

    override fun onUpgrade(db: SQLiteDatabase, oldVersion: Int, newVersion: Int) = Unit

    fun add(r: Recording) {
        writableDatabase.insert("tx", null, ContentValues().apply {
            put("time", r.time); put("freq", r.freq); put("label", r.label); put("mode", r.mode); put("seconds", r.seconds); put("snr", r.snr)
            put("ctcss", r.ctcss); put("path", r.path)
        })
        var bytes = 0L
        all().forEachIndexed { i, old ->
            bytes += File(old.path).length()
            if (i >= MAX_ROWS || bytes > MAX_BYTES) delete(old)
        }
    }

    /** Newest first. */
    fun all(): List<Recording> = readableDatabase.rawQuery("SELECT id, time, freq, label, mode, seconds, snr, ctcss, path FROM tx ORDER BY id DESC", null).use { c ->
        buildList {
            while (c.moveToNext()) add(Recording(c.getLong(0), c.getLong(1), c.getLong(2), c.getString(3), c.getString(4), c.getDouble(5), c.getDouble(6),
                if (c.isNull(7)) null else c.getDouble(7), c.getString(8)))
        }
    }

    fun delete(r: Recording) {
        File(r.path).delete()
        writableDatabase.delete("tx", "id = ?", arrayOf(r.id.toString()))
    }

    private companion object {
        const val MAX_ROWS = 2000
        const val MAX_BYTES = 1_000_000_000L
    }
}
