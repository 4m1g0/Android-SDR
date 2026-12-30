package org.lizardapps.sdr.ui

import android.content.Context
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.ViewConfiguration
import kotlin.math.hypot
import kotlin.math.max

/**
 * Moves and zooms at the same time, with any number of fingers, and goes on when one is lifted. Android's `ScaleGestureDetector` ignores
 * fingers that are close together and small movements, and does not move. [taps] sees the gesture only until it becomes a drag.
 */
class Drag(context: Context, private val taps: GestureDetector, private val onDrag: (Step) -> Unit) {
    /** The fingers were around ([x], [y]), moved by ([dx], [dy]) and separated by the factor [scale]. */
    class Step(val x: Float, val y: Float, val dx: Float, val dy: Float, val scale: Float, val fingers: Int)

    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private val near = 24 * context.resources.displayMetrics.density       // closer than this the ratio of distances is noise
    private var dragging = false
    private var x = 0f
    private var y = 0f
    private var spread = 0f

    fun onTouchEvent(e: MotionEvent) {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                dragging = false
                measure(e)
            }
            MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> {
                begin(e)
                measure(e)                              // from here on, with the fingers that stay
            }
            MotionEvent.ACTION_MOVE -> {
                val fromX = x
                val fromY = y
                val before = spread
                measure(e)
                if (dragging) onDrag(Step(fromX, fromY, x - fromX, y - fromY, if (e.pointerCount > 1) spread / before else 1f, e.pointerCount))
                else if (hypot(x - fromX, y - fromY) > slop) begin(e)
                else { x = fromX; y = fromY }           // not yet: keep the origin
            }
        }
        if (!dragging) taps.onTouchEvent(e)
    }

    private fun begin(e: MotionEvent) {
        if (dragging) return
        dragging = true
        val cancel = MotionEvent.obtain(e).apply { action = MotionEvent.ACTION_CANCEL }
        taps.onTouchEvent(cancel)
        cancel.recycle()
    }

    private fun measure(e: MotionEvent) {
        val stay = (0 until e.pointerCount).filter { e.actionMasked != MotionEvent.ACTION_POINTER_UP || it != e.actionIndex }
        x = stay.map { e.getX(it) }.average().toFloat()
        y = stay.map { e.getY(it) }.average().toFloat()
        spread = max(near, stay.map { hypot(e.getX(it) - x, e.getY(it) - y) }.average().toFloat() * 2)
    }
}
