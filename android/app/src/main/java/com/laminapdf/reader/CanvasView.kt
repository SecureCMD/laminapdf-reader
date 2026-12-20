// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.ClipData
import android.content.ClipboardManager
import android.graphics.Rect
import android.graphics.RectF
import android.view.ActionMode
import android.view.HapticFeedbackConstants
import android.view.Menu
import android.view.MenuItem
import android.view.View
import android.view.ViewConfiguration
import kotlin.math.abs
import android.annotation.SuppressLint
import android.content.Context
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLExt
import android.opengl.EGLSurface
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.view.Choreographer
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import java.util.concurrent.CountDownLatch

/**
 * Hosts the shared canvas on an OpenGL ES 3 surface drawn by its own render thread. A frame runs only when
 * the canvas asks for one (input, an animation, a finished tile), and it reaches the screen only when the
 * canvas says so: on e-paper the canvas uploads tiles without presenting until the page is final.
 */
@SuppressLint("ViewConstructor")
class CanvasView(context: Context, private val canvas: NativeCanvas) : SurfaceView(context), SurfaceHolder.Callback {
    private val ids = IntArray(MAX_POINTERS)
    private val xy = FloatArray(MAX_POINTERS * 2)
    private val renderer = RenderThread(canvas)

    /** E-paper update modes for presented frames, or null (set before frames are drawn). */
    var panel: BooxPanel?
        get() = renderer.panel
        set(value) {
            renderer.panel = value
        }

    init {
        holder.addCallback(this)
        canvas.onFrameRequested = { renderer.requestFrame() }
        canvas.onSelection = { selectionChanged() }
    }

    // ---- text selection: a finger held still selects the word under it; actions in the floating toolbar

    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private var pressX = 0f
    private var pressY = 0f
    private val longPress = Runnable {
        if (canvas.selectAt(pressX, pressY)) performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
    }
    private var actions: ActionMode? = null
    private var closingActions = false

    private fun watchLongPress(event: MotionEvent) {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                // The page may move: the toolbar waits until it has stopped.
                actions?.hide(HIDE_WHILE_MOVING)
                pressX = event.x
                pressY = event.y
                postDelayed(longPress, ViewConfiguration.getLongPressTimeout().toLong())
            }
            MotionEvent.ACTION_MOVE ->
                if (abs(event.x - pressX) > slop || abs(event.y - pressY) > slop) removeCallbacks(longPress)
            else -> {
                removeCallbacks(longPress)  // a second finger, a lift or a cancel
                if (event.actionMasked == MotionEvent.ACTION_UP || event.actionMasked == MotionEvent.ACTION_CANCEL) {
                    followSelection()
                }
            }
        }
    }

    private var lastBounds = RectF()

    /** Shows the toolbar again over the selection once it has stopped moving (a fling, a layout change). */
    private fun followSelection() {
        removeCallbacks(follow)
        lastBounds = RectF(Float.NaN, 0f, 0f, 0f)
        postDelayed(follow, FOLLOW_STEP_MS)
    }

    private val follow = object : Runnable {
        override fun run() {
            val mode = actions ?: return
            val b = canvas.selection().bounds
            if (b != lastBounds) {
                lastBounds = b
                postDelayed(this, FOLLOW_STEP_MS)
                return
            }
            // Off screen it stays hidden, until a touch brings the selection back.
            if (!RectF.intersects(b, RectF(0f, 0f, width.toFloat(), height.toFloat()))) return
            mode.invalidateContentRect()
            mode.hide(0)
        }
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (actions != null) {
            actions?.hide(HIDE_WHILE_MOVING)
            followSelection()
        }
    }

    private fun selectionChanged() {
        val s = canvas.selection()
        if (!s.active || s.dragging) {
            closeActions()
            return
        }
        if (!RectF.intersects(s.bounds, RectF(0f, 0f, width.toFloat(), height.toFloat()))) {
            actions?.hide(HIDE_WHILE_MOVING)
            return
        }
        actions?.let {
            it.invalidateContentRect()
            it.hide(0)
        } ?: run { actions = startActionMode(actionCallback, ActionMode.TYPE_FLOATING) }
    }

    private fun closeActions() {
        closingActions = true
        actions?.finish()
        actions = null
        closingActions = false
    }

    private val actionCallback = object : ActionMode.Callback2() {
        override fun onCreateActionMode(mode: ActionMode, menu: Menu): Boolean {
            menu.add(Menu.NONE, android.R.id.copy, Menu.NONE, android.R.string.copy)
            return true
        }

        override fun onPrepareActionMode(mode: ActionMode, menu: Menu) = false

        override fun onActionItemClicked(mode: ActionMode, item: MenuItem): Boolean {
            if (item.itemId != android.R.id.copy) return false
            canvas.selectedText()?.let {
                val clipboard = context.getSystemService(ClipboardManager::class.java)
                clipboard.setPrimaryClip(ClipData.newPlainText(null, it))
            }
            mode.finish()
            return true
        }

        override fun onDestroyActionMode(mode: ActionMode) {
            actions = null
            // Dismissed by the user (back, or the toolbar's own close): the selection goes with it.
            if (!closingActions) canvas.clearSelection()
        }

        override fun onGetContentRect(mode: ActionMode, view: View, outRect: Rect) {
            val b = canvas.selection().bounds
            outRect.set(
                b.left.toInt().coerceIn(0, width), b.top.toInt().coerceIn(0, height),
                b.right.toInt().coerceIn(0, width), b.bottom.toInt().coerceIn(0, height),
            )
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) = renderer.attach(holder.surface)

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) =
        renderer.resize(width, height)

    override fun surfaceDestroyed(holder: SurfaceHolder) = renderer.detach()

    /** Stops the render thread and frees GPU objects; call before [NativeCanvas.release]. */
    fun release() = renderer.quit()

    /** Mouse wheels and touchpads: scroll, or zoom around the pointer with Ctrl. */
    override fun onGenericMotionEvent(event: MotionEvent): Boolean {
        if (event.action != MotionEvent.ACTION_SCROLL) return super.onGenericMotionEvent(event)
        val v = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
        val h = event.getAxisValue(MotionEvent.AXIS_HSCROLL)
        if (event.metaState and KeyEvent.META_CTRL_ON != 0) {
            canvas.zoomAt(if (v > 0) 1.15f else if (v < 0) 1 / 1.15f else 1f, event.x, event.y)
        } else {
            // One wheel notch is about three lines; the axis is positive when the wheel turns away.
            val step = 64 * resources.displayMetrics.density
            canvas.scroll(h * step, -v * step)
        }
        return true
    }

    // ---- ink: with a tool chosen, the stylus draws and fingers move the pages (or one finger draws too)

    /** A tool is chosen: the stylus (and a finger, with [fingerDraws]) goes to the ink. */
    var inking = false

    /** One finger draws when inking; two fingers still move and zoom (the stroke started is dropped). */
    var fingerDraws = false

    private var stroking = false  // the gesture is an ink stroke
    private var strokePointer = -1
    private var resting = false  // the stylus lifted, a hand still rests on the screen: not a pan

    private fun eraserEnd(event: MotionEvent, index: Int) =
        event.getToolType(index) == MotionEvent.TOOL_TYPE_ERASER ||
            event.buttonState and MotionEvent.BUTTON_STYLUS_PRIMARY != 0

    private fun isStylus(event: MotionEvent, index: Int): Boolean {
        val t = event.getToolType(index)
        return t == MotionEvent.TOOL_TYPE_STYLUS || t == MotionEvent.TOOL_TYPE_ERASER
    }

    private fun sample(event: MotionEvent, index: Int, phase: Int, x: Float, y: Float, pressure: Float, timeNs: Long) {
        val p = if (isStylus(event, index)) pressure else -1f
        canvas.stylus(phase, x, y, p, eraserEnd(event, index), timeNs)
    }

    /** Returns true when the event belongs to an ink stroke. */
    private fun inkEvent(event: MotionEvent): Boolean {
        val action = event.actionMasked
        if (action == MotionEvent.ACTION_DOWN) {
            resting = false
            stroking = inking && (isStylus(event, 0) || fingerDraws)
            if (stroking) {
                strokePointer = event.getPointerId(0)
                if (!canvas.stylus(NativeCanvas.STYLUS_DOWN, event.x, event.y,
                        if (isStylus(event, 0)) event.pressure else -1f, eraserEnd(event, 0), timeNs(event))) {
                    stroking = false
                }
            }
            return stroking
        }
        if (resting) {
            if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) resting = false
            return true
        }
        if (!stroking) {
            // The stylus comes down while a hand already rests on the screen: the hand's gesture ends, the stylus
            // draws.
            val i = event.actionIndex
            if (action == MotionEvent.ACTION_POINTER_DOWN && inking && isStylus(event, i) &&
                canvas.stylus(NativeCanvas.STYLUS_DOWN, event.getX(i), event.getY(i), event.getPressure(i),
                    eraserEnd(event, i), timeNs(event))) {
                canvas.touch(0, ids, xy, timeNs(event), true)
                stroking = true
                strokePointer = event.getPointerId(i)
                return true
            }
            return false
        }
        val index = event.findPointerIndex(strokePointer)
        if (index < 0) return true
        when (action) {
            MotionEvent.ACTION_POINTER_DOWN -> {
                // A finger stroke and a second finger: they move the pages after all. A stylus ignores the palm.
                if (!isStylus(event, index)) {
                    canvas.stylus(NativeCanvas.STYLUS_CANCEL, event.getX(index), event.getY(index), -1f, false, timeNs(event))
                    stroking = false
                    return false
                }
            }
            MotionEvent.ACTION_MOVE -> {
                for (h in 0 until event.historySize) {
                    sample(event, index, NativeCanvas.STYLUS_MOVE, event.getHistoricalX(index, h),
                        event.getHistoricalY(index, h), event.getHistoricalPressure(index, h),
                        event.getHistoricalEventTime(h) * 1_000_000L)
                }
                sample(event, index, NativeCanvas.STYLUS_MOVE, event.getX(index), event.getY(index),
                    event.getPressure(index), timeNs(event))
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> if (event.getPointerId(event.actionIndex) == strokePointer) {
                sample(event, index, NativeCanvas.STYLUS_UP, event.getX(index), event.getY(index), event.getPressure(index), timeNs(event))
                stroking = false
                // Fingers still down were a resting hand: the rest of the gesture moves nothing.
                resting = action == MotionEvent.ACTION_POINTER_UP
            }
            MotionEvent.ACTION_CANCEL -> {
                sample(event, index, NativeCanvas.STYLUS_CANCEL, event.getX(index), event.getY(index), -1f, timeNs(event))
                stroking = false
            }
        }
        return true
    }

    private fun timeNs(event: MotionEvent) =
        if (Build.VERSION.SDK_INT >= 34) event.eventTimeNanos else event.eventTime * 1_000_000L

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        val wasStroking = stroking
        if (inkEvent(event)) return true
        if (wasStroking && event.actionMasked == MotionEvent.ACTION_POINTER_DOWN) {
            // The fingers take over from a dropped finger stroke: a new gesture with every pointer down.
            sendTouch(event)
            return true
        }
        watchLongPress(event)
        val action = event.actionMasked
        val cancelled = action == MotionEvent.ACTION_CANCEL
        val lifted = when (action) {
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> event.actionIndex
            else -> -1
        }
        // Earlier positions batched into this event first, for an accurate release velocity.
        if (action == MotionEvent.ACTION_MOVE) {
            for (h in 0 until event.historySize) {
                val n = minOf(event.pointerCount, MAX_POINTERS)
                for (i in 0 until n) {
                    ids[i] = event.getPointerId(i)
                    xy[2 * i] = event.getHistoricalX(i, h)
                    xy[2 * i + 1] = event.getHistoricalY(i, h)
                }
                canvas.touch(n, ids, xy, event.getHistoricalEventTime(h) * 1_000_000L, false)
            }
        }
        var n = 0
        if (!cancelled) {
            for (i in 0 until event.pointerCount) {
                if (i == lifted || n == MAX_POINTERS) continue
                ids[n] = event.getPointerId(i)
                xy[2 * n] = event.getX(i)
                xy[2 * n + 1] = event.getY(i)
                n++
            }
        }
        canvas.touch(n, ids, xy, timeNs(event), cancelled)
        return true
    }

    /** Every pointer of the event as down, for the camera. */
    private fun sendTouch(event: MotionEvent) {
        var n = 0
        for (i in 0 until minOf(event.pointerCount, MAX_POINTERS)) {
            ids[n] = event.getPointerId(i)
            xy[2 * n] = event.getX(i)
            xy[2 * n + 1] = event.getY(i)
            n++
        }
        canvas.touch(n, ids, xy, timeNs(event), false)
    }

    private companion object {
        const val MAX_POINTERS = 10
        const val HIDE_WHILE_MOVING = 60_000L
        const val FOLLOW_STEP_MS = 120L
    }
}

/**
 * EGL and frame pacing on one thread. The context outlives window surfaces (a 1x1 pbuffer keeps it current
 * while the window is gone), so tiles stay on the GPU across pauses.
 */
private class RenderThread(private val canvas: NativeCanvas) : Choreographer.FrameCallback {
    private val thread = HandlerThread("LaminaRender").apply { start() }
    private val handler = Handler(thread.looper)
    @Volatile var panel: BooxPanel? = null
    private var width = 0
    private var height = 0

    // Render thread only.
    private var display: EGLDisplay = EGL14.EGL_NO_DISPLAY
    private var config: EGLConfig? = null
    private var context: EGLContext = EGL14.EGL_NO_CONTEXT
    private var window: EGLSurface = EGL14.EGL_NO_SURFACE
    private var pbuffer: EGLSurface = EGL14.EGL_NO_SURFACE
    private val stats = FloatArray(NativeCanvas.STATS_SIZE)
    private val eglSize = IntArray(2)
    private var resized = false  // the last frame went into a buffer of another size
    private var resizeTries = 0  // frames presented since, should the buffer never take the size
    private var surface: Surface? = null
    private var attachedOnce = false
    private var scheduled = false
    private lateinit var choreographer: Choreographer

    init {
        handler.post { choreographer = Choreographer.getInstance() }
    }

    /** Any thread. */
    fun requestFrame() {
        handler.post { schedule() }
    }

    fun attach(surface: Surface) {
        handler.post {
            this.surface = surface
            createWindow()
        }
    }

    private fun createWindow() {
        val s = surface ?: return
        if (!ensureContext()) return
        window = EGL14.eglCreateWindowSurface(display, config, s, intArrayOf(EGL14.EGL_NONE), 0)
        if (window == EGL14.EGL_NO_SURFACE) {
            Log.w(TAG, "eglCreateWindowSurface failed: 0x%x".format(EGL14.eglGetError()))
            return
        }
        makeCurrent(window)
        canvas.refresh(false)  // a new window shows nothing of ours yet
        schedule()
    }

    fun resize(width: Int, height: Int) {
        handler.post {
            this.width = width
            this.height = height
            canvas.resize(width, height)
            schedule()
        }
    }

    /** Blocks until the window surface is gone, as SurfaceHolder.Callback requires. */
    fun detach() = runAndWait {
        surface = null
        if (window != EGL14.EGL_NO_SURFACE) {
            makeCurrent(pbuffer)
            EGL14.eglDestroySurface(display, window)
            window = EGL14.EGL_NO_SURFACE
        }
    }

    fun quit() {
        runAndWait {
            if (scheduled) choreographer.removeFrameCallback(this)
            scheduled = false
            if (context != EGL14.EGL_NO_CONTEXT) {
                makeCurrent(if (window != EGL14.EGL_NO_SURFACE) window else pbuffer)
                canvas.gpuDetach(contextLost = false)
                EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
                if (window != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, window)
                if (pbuffer != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, pbuffer)
                EGL14.eglDestroyContext(display, context)
                EGL14.eglTerminate(display)
            }
            window = EGL14.EGL_NO_SURFACE
            pbuffer = EGL14.EGL_NO_SURFACE
            context = EGL14.EGL_NO_CONTEXT
        }
        thread.quitSafely()
        thread.join()
    }

    override fun doFrame(frameTimeNanos: Long) {
        scheduled = false
        if (window == EGL14.EGL_NO_SURFACE) return
        val r = canvas.draw(frameTimeNanos)
        if (r and NativeCanvas.DRAW_PRESENT != 0) {
            // The window's buffers take a new size a frame or two after the view's: a frame drawn for the new size
            // into an old buffer is shown cropped. E-paper presents only when something changes, so once the
            // buffer has caught up the frame goes again.
            EGL14.eglQuerySurface(display, window, EGL14.EGL_WIDTH, eglSize, 0)
            EGL14.eglQuerySurface(display, window, EGL14.EGL_HEIGHT, eglSize, 1)
            resized = (eglSize[0] != width || eglSize[1] != height) && ++resizeTries <= 8
            if (!resized) resizeTries = 0
            val update = NativeCanvas.updateOf(r)
            val s = surface
            if (update != NativeCanvas.UPDATE_NORMAL && s != null) panel?.mark(s, width, height, update)
            if (BuildConfig.DEBUG && NativeCanvas.updateOf(r) != NativeCanvas.UPDATE_NORMAL) {
                canvas.stats(stats)
                Log.d(
                    TAG,
                    "present update=%d settle=%.0f ms frame=%.1f ms level=%d queued=%d busy=%d done=%d tile=%.1f ms".format(
                        NativeCanvas.updateOf(r), stats[18], stats[0], stats[15].toInt(), stats[7].toInt(),
                        stats[8].toInt(), stats[9].toInt(), stats[10],
                    ),
                )
            }
            if (!EGL14.eglSwapBuffers(display, window)) {
                val error = EGL14.eglGetError()
                if (error == EGL14.EGL_CONTEXT_LOST) contextLost() else Log.w(TAG, "swap failed: 0x%x".format(error))
            }
        }
        if (resized) {
            canvas.refresh(false)
            schedule()
        } else if (r and NativeCanvas.DRAW_AGAIN != 0) {
            schedule()
        }
    }

    private fun schedule() {
        if (scheduled || window == EGL14.EGL_NO_SURFACE) return
        scheduled = true
        choreographer.postFrameCallback(this)
    }

    private fun ensureContext(): Boolean {
        if (context != EGL14.EGL_NO_CONTEXT) return true
        display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val version = IntArray(2)
        if (!EGL14.eglInitialize(display, version, 0, version, 1)) return false
        val attributes = intArrayOf(
            EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_ALPHA_SIZE, 8,
            EGL14.EGL_RENDERABLE_TYPE, EGLExt.EGL_OPENGL_ES3_BIT_KHR,
            EGL14.EGL_SURFACE_TYPE, EGL14.EGL_WINDOW_BIT or EGL14.EGL_PBUFFER_BIT,
            EGL14.EGL_NONE,
        )
        val configs = arrayOfNulls<EGLConfig>(1)
        val count = IntArray(1)
        if (!EGL14.eglChooseConfig(display, attributes, 0, configs, 0, 1, count, 0) || count[0] == 0) return false
        config = configs[0]
        context = EGL14.eglCreateContext(
            display, config, EGL14.EGL_NO_CONTEXT, intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL14.EGL_NONE), 0,
        )
        if (context == EGL14.EGL_NO_CONTEXT) return false
        pbuffer = EGL14.eglCreatePbufferSurface(
            display, config, intArrayOf(EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE), 0,
        )
        makeCurrent(pbuffer)
        // A new context: GPU objects from a previous one are gone.
        canvas.gpuAttach(contextLost = attachedOnce)
        attachedOnce = true
        return true
    }

    private fun contextLost() {
        Log.w(TAG, "EGL context lost")
        EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
        canvas.gpuDetach(contextLost = true)
        if (window != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, window)
        if (pbuffer != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, pbuffer)
        EGL14.eglDestroyContext(display, context)
        window = EGL14.EGL_NO_SURFACE
        pbuffer = EGL14.EGL_NO_SURFACE
        context = EGL14.EGL_NO_CONTEXT
        createWindow()  // a new context and window on the same surface; tiles are rendered again
    }

    private fun makeCurrent(surface: EGLSurface) {
        if (!EGL14.eglMakeCurrent(display, surface, surface, context))
            Log.w(TAG, "eglMakeCurrent failed: 0x%x".format(EGL14.eglGetError()))
    }

    private fun runAndWait(block: () -> Unit) {
        val done = CountDownLatch(1)
        handler.post {
            try {
                block()
            } finally {
                done.countDown()
            }
        }
        done.await()
    }

    private companion object {
        const val TAG = "LaminaReader"
    }
}
