// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.annotation.SuppressLint
import android.content.Context
import android.opengl.GLSurfaceView
import android.os.Build
import android.view.MotionEvent
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10

/**
 * Hosts the shared canvas on an OpenGL ES 3 surface. Frames are drawn only when the canvas asks for one
 * (input, an animation, a finished tile): nothing runs at rest.
 */
@SuppressLint("ViewConstructor")
class CanvasView(context: Context, private val canvas: NativeCanvas) : GLSurfaceView(context) {
    private val ids = IntArray(MAX_POINTERS)
    private val xy = FloatArray(MAX_POINTERS * 2)
    private var attachedOnce = false

    init {
        setEGLContextClientVersion(3)
        preserveEGLContextOnPause = true
        setRenderer(object : Renderer {
            override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
                // A new context: GPU objects from a previous one are gone.
                canvas.gpuAttach(contextLost = attachedOnce)
                attachedOnce = true
            }

            override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) = canvas.resize(width, height)

            override fun onDrawFrame(gl: GL10?) {
                if (canvas.draw(System.nanoTime())) requestRender()
            }
        })
        renderMode = RENDERMODE_WHEN_DIRTY
        canvas.onFrameRequested = { requestRender() }
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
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
        val timeNs = if (Build.VERSION.SDK_INT >= 34) event.eventTimeNanos else event.eventTime * 1_000_000L
        canvas.touch(n, ids, xy, timeNs, cancelled)
        return true
    }

    private companion object {
        const val MAX_POINTERS = 10
    }
}
