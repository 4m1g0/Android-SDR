package org.lizardapps.sdr

/** One whole sweep: a byte per bin, as in the tape of the radio (see `ui/PastRows.kt`). */
class SweepLine(val time: Long, val center: Double, val span: Double, val levels: ByteArray, val signals: List<Signal>)

/** The sweeps of the last [Past.minutes], for each range that has been looked at. In memory only, like [History], which has the moment shown. */
object SweepHistory {
    private const val EVERY_MS = 500L                       // a narrow range is swept many times a second: 2 kB each
    private val ranges = HashMap<Pair<Double, Double>, ArrayList<SweepLine>>()

    /** Where to begin so that times grow: the first line at or after [time]. */
    private fun ArrayList<SweepLine>.from(time: Long) = binarySearch { if (it.time < time) -1 else 1 }.let { -it - 1 }

    @Synchronized fun add(center: Double, span: Double, signals: List<Signal>, now: Long, levels: () -> ByteArray) {
        val all = ranges.getOrPut(center to span) { ArrayList() }
        if (all.isNotEmpty() && now - all.last().time < EVERY_MS) return
        all.add(SweepLine(now, center, span, levels(), signals))
        val old = History.oldest(now)
        val i = ranges.values.iterator()
        while (i.hasNext()) {
            val list = i.next()
            val n = list.from(old)
            if (n > 0) list.subList(0, n).clear()
            if (list.isEmpty()) i.remove()
        }
    }

    @Synchronized fun range(center: Double, span: Double) = ranges[center to span]?.takeIf { it.isNotEmpty() }?.let { it.first().time to it.last().time }

    /** The last [count] sweeps until [at], the newest one first. */
    @Synchronized fun until(center: Double, span: Double, at: Long, count: Int): List<SweepLine> {
        val all = ranges[center to span] ?: return emptyList()
        val end = all.from(at + 1).coerceAtLeast(minOf(1, all.size))
        return all.subList(maxOf(0, end - count), end).reversed()
    }
}
