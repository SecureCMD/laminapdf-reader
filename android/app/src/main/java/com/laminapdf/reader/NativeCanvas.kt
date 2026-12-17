// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

/** The shared canvas (C++). Created and destroyed on the main thread; frames come from [CanvasView]. */
class NativeCanvas(density: Float) {
    private var handle: Long = nativeCreate(density)

    /** Set by the view: asks it for a frame. Called on the main thread. */
    var onFrameRequested: (() -> Unit)? = null

    fun open(fd: Int): Int = nativeOpenFd(handle, fd)
    val pageCount: Int get() = nativePageCount(handle)

    // GL thread.
    fun gpuAttach(contextLost: Boolean): Int = nativeGpuAttach(handle, contextLost)
    fun resize(width: Int, height: Int) = nativeResize(handle, width, height)
    fun draw(frameTimeNs: Long): Boolean = nativeDraw(handle, frameTimeNs)

    // Main thread.
    fun touch(count: Int, ids: IntArray, xy: FloatArray, timeNs: Long, cancelled: Boolean) =
        nativeTouch(handle, count, ids, xy, timeNs, cancelled)

    fun stats(out: FloatArray) = nativeStats(handle, out)

    /** After the GL thread has stopped. */
    fun release() {
        if (handle != 0L) nativeDestroy(handle)
        handle = 0L
    }

    @Suppress("unused") // called from native code
    private fun requestFrame() {
        onFrameRequested?.invoke()
    }

    private external fun nativeCreate(density: Float): Long
    private external fun nativeDestroy(handle: Long)
    private external fun nativeOpenFd(handle: Long, fd: Int): Int
    private external fun nativePageCount(handle: Long): Int
    private external fun nativeGpuAttach(handle: Long, contextLost: Boolean): Int
    private external fun nativeResize(handle: Long, width: Int, height: Int)
    private external fun nativeDraw(handle: Long, frameTimeNs: Long): Boolean
    private external fun nativeTouch(handle: Long, count: Int, ids: IntArray, xy: FloatArray, timeNs: Long, cancelled: Boolean)
    private external fun nativeStats(handle: Long, out: FloatArray)

    companion object {
        const val STATUS_OK = 0
        const val STATUS_PASSWORD = 4
        const val STATS_SIZE = 16

        init {
            System.loadLibrary("lpr_jni")
        }
    }
}
