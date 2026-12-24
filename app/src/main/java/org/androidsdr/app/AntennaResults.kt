package org.androidsdr.app

import java.math.BigDecimal
import java.math.RoundingMode
import kotlin.math.abs
import kotlin.math.floor
import kotlin.math.log10
import kotlin.math.max
import kotlin.math.pow

/*
 * Results of a field test of antennas. Port of websdr/apps/antennas/measure.py (web-sdr, GPL-3.0-or-later).
 *
 * Everything is a comparison made with the same transmitter, place, height, cable, receiver and gain, so neither the power of the transmitter nor the
 * calibration of the receiver matter. With one antenna of known gain in the test the others get an absolute gain (the substitution method).
 * Angles of the pattern are degrees clockwise seen from above, 0 = the front of the antenna.
 */

/** A level measured, in dB relative to full scale. [below]: under the noise, so only an upper limit. */
data class Level(val db: Double, val snr: Double, val spread: Double, val below: Boolean, val clipped: Boolean, val count: Int = 1, val time: Long = 0)

/** An antenna of a test. [antenna]: its id in the catalogue; [reference]: its gain in dBi, if known; [check]: the first position again, at the end. */
data class Run(val id: String, val name: String, val antenna: String? = null, val reference: Double? = null, val points: Map<Int, Level> = emptyMap(),
    val check: Level? = null, val unchecked: Boolean = false)

/** [turn]: the antenna turns; otherwise the transmitter goes around it. [gain] in tenths of dB, like everywhere. */
data class FieldTest(val id: String, val name: String, val created: Long, val hz: Double, val width: Int = 30_000, val bursts: Boolean = false, val gain: Int = 200,
    val distance: Double? = null, val positions: Int = 12, val turn: Boolean = true, val runs: List<Run> = emptyList()) {
    val step get() = 360.0 / positions
    /** What would make the measurements incomparable cannot change once there is one. */
    val locked get() = runs.any { it.points.isNotEmpty() }
    /** Of the pattern: with the antenna turned to the right, the signal comes from its left. */
    fun angle(position: Int) = if (turn) (360 - step * position) % 360 else step * position
}

enum class Trouble { CLIPPED, DRIFT, MOVED, SILENT, NARROW }

/** [curve]: level every 5 degrees. [main]: at the maximum, or the average around if it is the same in every direction. */
data class RunResult(val run: Run, val complete: Boolean, val main: Double? = null, val omni: Boolean = false, val beam: Int? = null, val frontBack: Double? = null,
    val frontBackMin: Boolean = false, val variation: Double? = null, val drift: Double? = null, val curve: List<Double>? = null, val troubles: List<Trouble> = emptyList(),
    val relative: Double? = null, val gain: Double? = null)

/** [reference]: the antenna of known gain; [base]: what the others are compared with. */
data class TestResult(val runs: List<RunResult>, val reference: Run?, val base: Run?)

private const val OMNI = 5.0                            // a pattern with less variation than this has no front
/** Decimal and exact, half to even: multiplying first turns the 2.1499… of a 2.15 into a tie. */
private fun round(v: Double, decimals: Int) = if (v.isFinite()) BigDecimal(v).setScale(decimals, RoundingMode.HALF_EVEN).toDouble() else v

private fun result(t: FieldTest, r: Run): RunResult {
    val got = r.points.map { (i, p) -> t.angle(i) to p }.sortedBy { it.first }
    val drift = r.points[0]?.let { first -> r.check?.let { round(it.db - first.db, 2) } }
    val troubles = mutableListOf<Trouble>()
    if (got.any { it.second.clipped }) troubles += Trouble.CLIPPED
    if (drift != null && abs(drift) > 1.5) troubles += Trouble.DRIFT
    if (got.any { it.second.spread > 3 && !it.second.below }) troubles += Trouble.MOVED
    val out = RunResult(r, got.size == t.positions, drift = drift, troubles = troubles)
    if (!out.complete) return out
    if (t.positions == 1) return out.copy(main = got[0].second.run { if (below) null else db })
    if (got.all { it.second.below }) return out.copy(troubles = troubles + Trouble.SILENT)
    val n = got.size
    val fine = List(360) { d ->                         // straight lines in dB: nothing is invented between the points
        val x = if (d < got[0].first) d + 360.0 else d.toDouble()
        val k = got.indexOfLast { it.first <= x }
        val from = got[k].first
        val to = if (k + 1 < n) got[k + 1].first else got[0].first + 360
        val a = got[k].second.db
        a + (got[(k + 1) % n].second.db - a) * (x - from) / (to - from)
    }
    val top = got.maxOf { it.second.db }
    val spread = top - got.minOf { it.second.db }
    val base = out.copy(omni = spread < OMNI, variation = round(spread, 1), curve = fine.filterIndexed { i, _ -> i % 5 == 0 })
    // the average cancels most of what reflections do
    if (base.omni) return base.copy(main = round(10 * log10(got.map { 10.0.pow(it.second.db / 10) }.average()), 2))
    val peak = got.first { it.second.db == top }.first
    val back = (peak + 180) % 360
    fun at(deg: Double) = fine[floor((Math.rint(deg) % 360 + 360) % 360).toInt()]
    val near = got.minBy { abs((it.first - back + 540) % 360 - 180) }.second
    val whole = base.copy(main = round(top, 2), frontBack = round(top - at(back), 1), frontBackMin = near.below)
    val sides = listOf(1, -1).map { s -> (1..180).firstOrNull { at(peak + s * it) < top - 3 } ?: return whole }
    return if (sides.sum() >= 1.5 * 360 / t.positions) whole.copy(beam = sides.sum()) else whole.copy(troubles = troubles + Trouble.NARROW)
}

fun results(t: FieldTest): TestResult {
    val runs = t.runs.map { result(t, it) }
    val good = runs.filter { r -> r.main != null && r.run.points.values.none { it.clipped } }
    val ref = good.firstOrNull { it.run.reference != null }
    val base = ref ?: good.firstOrNull()
    return TestResult(runs.map { r ->
        if (base == null || r !in good) r
        else r.copy(relative = round(r.main!! - base.main!!, 1), gain = ref?.let { round(r.main - it.main!! + it.run.reference!!, 1) })
    }, ref?.run, base?.run)
}

/** At least ten wavelengths between the antennas. */
fun leastDistance(hz: Double) = max(10 * 299_792_458 / hz, 3.0)

fun csv(t: FieldTest) = buildString {
    append("antenna,position,angle_deg,level_dbfs,snr_db,spread_db,below_noise,overloaded\n")
    for (r in t.runs) {
        val name = r.name.trimStart('=', '+', '-', '@').ifEmpty { "antenna" }.replace("\"", "\"\"")       // a spreadsheet must not take it for a formula
        for ((i, p) in r.points.toSortedMap()) append("\"$name\",$i,${t.angle(i)},${p.db},${p.snr},${p.spread},${if (p.below) 1 else 0},${if (p.clipped) 1 else 0}\n")
    }
}
