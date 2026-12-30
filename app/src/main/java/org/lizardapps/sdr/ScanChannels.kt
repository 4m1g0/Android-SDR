package org.lizardapps.sdr

import androidx.annotation.StringRes

data class ScanChannel(val freq: Long, val label: String, val mode: Mode, val bandwidth: Int, val priority: Boolean = false) {
    /** The format of the `channels` command of `native/core/scanner.cpp`. */
    fun line() = "$freq|${mode.ordinal}|$bandwidth|${if (priority) 1 else 0}"
}

private fun grid(first: Long, last: Long, step: Long, label: (Int) -> String = { "" }) =
    (0..((last - first) / step).toInt()).map { first + it * step to label(it) }

private val CB_KHZ = listOf(26965, 26975, 26985, 27005, 27015, 27025, 27035, 27055, 27065, 27075, 27085, 27105, 27115, 27125, 27135, 27155, 27165, 27175,
    27185, 27205, 27215, 27225, 27255, 27235, 27245) + List(15) { 27265 + 10 * it }

private fun marine() = ((1..28) + (60..88)).flatMap { n ->
    val f = if (n <= 28) 156_000_000L + 50_000 * n else 156_025_000L + 50_000 * (n - 60)
    val name = "Marine $n" + when (n) { 16 -> " (distress)"; 70 -> " (DSC)"; else -> "" }
    if (n in 1..5 || n == 7 || n in 18..28 || n in 60..66 || n in 78..86) listOf(f to "$name ship", f + 4_600_000 to "$name coast") else listOf(f to name)
}

/** Channel plans, from `websdr/apps/scanner/presets.py` of web-sdr. */
enum class ScanPreset(@param:StringRes val title: Int, val mode: Mode, val bandwidth: Int, table: () -> List<Pair<Long, String>>) {
    PMR446(R.string.scan_pmr446, Mode.NFM, 12_500, { grid(446_006_250, 446_193_750, 12_500) { "PMR ${it + 1}" } }),
    LPD433(R.string.scan_lpd433, Mode.NFM, 25_000, { grid(433_075_000, 434_775_000, 25_000) { "LPD ${it + 1}" } }),
    CB_AM(R.string.scan_cb_am, Mode.AM, 8_000, { CB_KHZ.mapIndexed { i, k -> k * 1000L to "CB ${i + 1}" } }),
    CB_FM(R.string.scan_cb_fm, Mode.NFM, 10_000, { CB_KHZ.mapIndexed { i, k -> k * 1000L to "CB ${i + 1}" } }),
    MARINE(R.string.scan_marine, Mode.NFM, 25_000, ::marine),
    AIR(R.string.scan_air, Mode.AM, 10_000, { grid(118_000_000, 136_975_000, 25_000) }),
    HAM2M(R.string.scan_ham2m, Mode.NFM, 12_500, { grid(144_000_000, 146_000_000, 12_500) }),
    HAM70(R.string.scan_ham70, Mode.NFM, 12_500, { grid(430_000_000, 440_000_000, 12_500) }),
    VHF(R.string.scan_vhf, Mode.NFM, 12_500, { grid(150_000_000, 174_000_000, 12_500) }),
    UHF(R.string.scan_uhf, Mode.NFM, 12_500, { grid(450_000_000, 470_000_000, 12_500) });

    val channels by lazy { table().map { (f, label) -> ScanChannel(f, label, mode, bandwidth) } }
}
