package org.androidsdr.app

import android.content.ClipData
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.os.Environment
import android.provider.MediaStore
import android.util.Log
import androidx.core.content.FileProvider
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File

/** Files for other applications. */
object Share {
    /** Writes a file and opens the menu of Android to send it. False if it could not be written. Call it from the main thread. */
    suspend fun send(from: Context, name: String, type: String, write: (File) -> Unit): Boolean {
        val uri = withContext(Dispatchers.IO) {
            runCatching {
                val folder = File(from.cacheDir, "share").apply { mkdirs() }
                folder.listFiles()?.filter { System.currentTimeMillis() - it.lastModified() > 3_600_000 }?.forEach { it.delete() }
                FileProvider.getUriForFile(from, from.packageName + ".files", File(folder, name).also(write))
            }.onFailure { Log.w("sdr", "not shared", it) }.getOrNull()
        } ?: return false
        val send = Intent(Intent.ACTION_SEND).setType(type).putExtra(Intent.EXTRA_STREAM, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        send.clipData = ClipData.newRawUri(null, uri)
        from.startActivity(Intent.createChooser(send, null))
        return true
    }

    /** Leaves a file in Download/AndroidSDR, where any file manager finds it. */
    suspend fun download(c: Context, name: String, type: String, write: (File) -> Unit): Boolean = withContext(Dispatchers.IO) {
        val part = File.createTempFile("save", null, c.cacheDir)
        val r = c.contentResolver
        try {
            write(part)
            val uri = r.insert(MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), ContentValues().apply {
                put(MediaStore.MediaColumns.DISPLAY_NAME, name)
                put(MediaStore.MediaColumns.MIME_TYPE, type)
                put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/AndroidSDR")
            })!!
            runCatching { r.openOutputStream(uri)!!.use { o -> part.inputStream().use { it.copyTo(o) } } }.onFailure { r.delete(uri, null, null) }.getOrThrow()
            true
        } catch (e: Exception) {
            Log.w("sdr", "not saved", e)
            false
        } finally {
            part.delete()
        }
    }
}
