package org.lizardapps.sdr

/** The C++ receiver (see `cpp/jni.cpp`). Hardware calls block on USB: only [Radio]'s control thread makes them. */
object Native {
    const val BINS = 2048

    init { System.loadLibrary("lizardsdr") }

    external fun start(app: Int, fd: Int, hackrf: Boolean, path: String?, center: Double, rate: Int, gain: Int, ppm: Int, bias: Boolean): String?
    external fun halt()
    external fun launch(app: Int, center: Double, rate: Int): String?
    external fun stop()
    external fun tune(hz: Double): Boolean
    external fun setGain(tenths: Int)
    external fun setPpm(ppm: Int)
    external fun setBias(on: Boolean)
    external fun sourceName(): String
    external fun gains(): IntArray
    external fun setDeemphasis(us: Double)
    external fun setDemod(mode: Int, vfo: Double, bandwidth: Double, squelch: Boolean, squelchDb: Double)
    external fun setVolume(v: Float)
    external fun set(key: String, value: String)
    external fun forget()
    external fun status(out: DoubleArray)
    external fun nextLine(out: FloatArray, meta: DoubleArray): Boolean
    external fun nextMessage(): ByteArray?
    external fun loraQuery(what: String, args: String): ByteArray
    external fun satCatalog(): ByteArray
    external fun satPasses(tle: String, lat: Double, lon: Double, from: Double, hours: Double, minElevation: Double): ByteArray
    external fun satLive(tle: String, lat: Double, lon: Double, time: Double): ByteArray
    external fun satTrack(tle: String, number: Int, lat: Double, lon: Double, from: Double, to: Double, step: Double): ByteArray
    external fun antennaInfo(): ByteArray
    external fun antennaDesign(type: String, hz: Double, params: String, tune: Boolean): ByteArray
    external fun antennaStation(params: String): ByteArray
    external fun rewindConfig(dir: String, minutes: Double)
    external fun rewindHold(on: Boolean)
    external fun rewindSeek(time: Double)
    external fun rewindSlot(slot: Long)
    external fun rewindPlay(on: Boolean)
    external fun rewindLoop(from: Double, to: Double)
    external fun rewindLive()
    external fun rewindInfo(out: DoubleArray)
    external fun rewindMarks(): DoubleArray
    external fun rewindRows(first: Long, rows: ByteArray, centers: DoubleArray)
    external fun rewindSave(fd: Int, from: Double, to: Double, iq: Boolean, center: Double, mode: Int, vfo: Double, bandwidth: Double, squelch: Boolean, squelchDb: Double): Double
    external fun rewindCancel()
    external fun rewindSaved(): Double
    external fun tetraCodec(names: Array<String>, files: Array<ByteArray>): String?
    external fun aprsNetLine(line: ByteArray, now: Double)
    external fun aprsNetList(lat: Double, lon: Double, now: Double, oldest: Double): ByteArray
    external fun aprsNetClear()
}
