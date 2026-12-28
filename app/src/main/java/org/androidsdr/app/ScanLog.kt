package org.androidsdr.app

import android.content.ContentValues
import android.content.Context
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import java.io.File

data class Recording(val id: Long, val time: Long, val freq: Long, val label: String, val mode: String, val seconds: Double, val snr: Double, val ctcss: Double?, val path: String, val kept: Boolean = false)

/**
 * Transmissions recorded by the scanner. Those not [Recording.kept] go after a while, and also when there are more than [maxRows] or [maxBytes] of them.
 * It works on the disk: not for the main thread. The parameters are for the tests.
 */
class ScanLog(context: Context, name: String = "scanner.db", val dir: File = File(context.filesDir, "scanner"), private val maxRows: Int = 2000,
    private val maxBytes: Long = 1_000_000_000L) : SQLiteOpenHelper(context, name, null, 2) {
    init { dir.mkdirs() }

    override fun onCreate(db: SQLiteDatabase) =
        db.execSQL("CREATE TABLE tx (id INTEGER PRIMARY KEY, time INTEGER, freq INTEGER, label TEXT, mode TEXT, seconds REAL, snr REAL, ctcss REAL, path TEXT, kept INTEGER NOT NULL DEFAULT 0)")

    override fun onUpgrade(db: SQLiteDatabase, oldVersion: Int, newVersion: Int) {
        if (oldVersion < 2) db.execSQL("ALTER TABLE tx ADD COLUMN kept INTEGER NOT NULL DEFAULT 0")     // the recordings stay
    }

    fun add(r: Recording) {
        writableDatabase.insert("tx", null, ContentValues().apply {
            put("time", r.time); put("freq", r.freq); put("label", r.label); put("mode", r.mode); put("seconds", r.seconds); put("snr", r.snr)
            put("ctcss", r.ctcss); put("path", r.path); put("kept", r.kept)
        })
    }

    /** Newest first. */
    fun all(): List<Recording> = readableDatabase.rawQuery("SELECT id, time, freq, label, mode, seconds, snr, ctcss, path, kept FROM tx ORDER BY id DESC", null).use { c ->
        buildList {
            while (c.moveToNext()) add(Recording(c.getLong(0), c.getLong(1), c.getLong(2), c.getString(3), c.getString(4), c.getDouble(5), c.getDouble(6),
                if (c.isNull(7)) null else c.getDouble(7), c.getString(8), c.getInt(9) != 0))
        }
    }

    fun keep(r: Recording, on: Boolean) {
        writableDatabase.update("tx", ContentValues().apply { put("kept", on) }, "id = ?", arrayOf(r.id.toString()))
    }

    fun delete(r: Recording) {
        File(r.path).delete()
        writableDatabase.delete("tx", "id = ?", arrayOf(r.id.toString()))
    }

    /** All those not kept, and the kept ones too if [keptToo]. */
    fun erase(keptToo: Boolean) = remove(all().filter { keptToo || !it.kept })

    /**
     * Removes what has expired or does not fit, and the files nobody knows of. [minutes]: how long they last, 0 = for ever. [since]: nothing is older
     * than this for the expiry (when the user was told that they expire; MAX_VALUE = not told yet). [playing]: the file being heard, which stays.
     */
    fun prune(now: Long, minutes: Int, since: Long, playing: String?) {
        var bytes = 0L
        remove(all().filter { !it.kept }.filterIndexed { i, r ->
            bytes += File(r.path).length()
            val expired = minutes > 0 && maxOf(r.time + (r.seconds * 1000).toLong(), since) < now - minutes * 60_000L
            r.path != playing && (expired || i >= maxRows || bytes > maxBytes)
        })
        // Left by a process that Android ended. One being recorded now is in no row either, but it cannot be an hour old: they last minutes.
        val known = all().map { File(it.path).name }.toSet()
        dir.listFiles()?.filter { it.name.endsWith(".wav") && it.name !in known && it.path != playing && it.lastModified() < now - 3_600_000 }?.forEach { it.delete() }
    }

    private fun remove(gone: List<Recording>) {
        if (gone.isEmpty()) return
        val db = writableDatabase
        db.beginTransaction()
        try {
            for (r in gone) delete(r)
            db.setTransactionSuccessful()
        } finally {
            db.endTransaction()
        }
    }
}
