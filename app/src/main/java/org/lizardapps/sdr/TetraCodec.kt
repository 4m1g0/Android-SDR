package org.lizardapps.sdr

import android.util.Log
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.util.zip.ZipInputStream

/**
 * The voice of TETRA. The speech codec of ETSI cannot be distributed with the application: the first time that TETRA is opened its source code is
 * downloaded from etsi.org and kept, and in every process it is compiled in memory (`native/tetra_codec/codec_run.h`), which takes some milliseconds.
 */
object TetraCodec {
    enum class State { NONE, PREPARING, READY, OFFLINE, FAILED }

    private const val SOURCE = "https://www.etsi.org/deliver/etsi_en/300300_300399/30039502/01.03.01_60/en_30039502v010301p0.zip"
    private const val SHA256 = "1fe18c4773c8ccb52ef23ca5b4a0b0841b38d54ddd5d9c7d86eb8b060f132f39"

    private val _state = MutableStateFlow(State.NONE)
    val state = _state.asStateFlow()
    private val scope = CoroutineScope(Dispatchers.IO)
    private lateinit var file: File

    fun init(folder: File) { file = File(folder, "etsi-codec.zip") }

    /** Does nothing if it is ready or on its way. */
    fun prepare() {
        val now = _state.value
        if (now == State.READY || now == State.PREPARING || !_state.compareAndSet(now, State.PREPARING)) return
        scope.launch {
            _state.value = try {
                val zip = kept() ?: download().also(::keep)
                val error = compile(zip)
                if (error != null) Log.e("sdr", "TETRA codec: $error")
                if (error == null) State.READY else State.FAILED
            } catch (e: IOException) {
                Log.w("sdr", "TETRA codec", e)
                State.OFFLINE
            }
        }
    }

    private fun good(zip: ByteArray) = MessageDigest.getInstance("SHA-256").digest(zip).joinToString("") { "%02x".format(it) } == SHA256
    private fun kept() = file.takeIf { it.exists() }?.readBytes()?.takeIf(::good)

    private fun keep(zip: ByteArray) {
        val part = File(file.path + ".part")
        part.writeBytes(zip)
        part.renameTo(file)
    }

    /** What comes is going to be executed: only the file that is known. */
    private fun download(): ByteArray {
        val c = URL(SOURCE).openConnection() as HttpURLConnection
        c.setRequestProperty("User-Agent", "codec-setup/1.0")
        c.connectTimeout = 15_000
        c.readTimeout = 15_000
        try {
            if (c.responseCode != 200) throw IOException("HTTP ${c.responseCode}")
            val zip = c.inputStream.use { it.readBytes() }
            if (!good(zip)) throw IOException("not the expected file: ${zip.size} bytes")
            return zip
        } finally {
            c.disconnect()
        }
    }

    private fun compile(zip: ByteArray): String? {
        val files = LinkedHashMap<String, ByteArray>()
        ZipInputStream(zip.inputStream()).use { z ->
            while (true) {
                val e = z.nextEntry ?: break
                if (e.name.startsWith("C-CODE/") && !e.isDirectory) files[e.name.substringAfter('/').lowercase(java.util.Locale.ROOT)] = z.readBytes()
            }
        }
        return Native.tetraCodec(files.keys.toTypedArray(), files.values.toTypedArray())
    }
}
