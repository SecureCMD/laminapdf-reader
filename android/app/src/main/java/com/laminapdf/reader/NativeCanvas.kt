// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

/**
 * The shared canvas (C++). Created and destroyed on the main thread; frames come from the render thread of
 * [CanvasView]. Events arrive on the main thread, inside the calls that cause them.
 */
/** cacheBytes: GPU memory for tiles (0 = the canvas default). */
class NativeCanvas(density: Float, cacheBytes: Long = 0) {
    private var handle: Long = nativeCreate(density, cacheBytes)
    private val life = Any()
    private val trimmer = java.util.concurrent.Executors.newSingleThreadExecutor()

    /** Set by the view: asks it for a frame. Called on the main thread. */
    var onFrameRequested: (() -> Unit)? = null

    /** A centre tap on a paged screen: show or hide the reading menu. */
    var onMenu: (() -> Unit)? = null

    /** The page read changed (0-based), by input or a command. */
    var onPage: ((Int) -> Unit)? = null

    fun open(fd: Int): Int = nativeOpenFd(handle, fd)
    val pageCount: Int get() = nativePageCount(handle)

    // Render thread.
    fun gpuAttach(contextLost: Boolean): Int = nativeGpuAttach(handle, contextLost)
    fun gpuDetach(contextLost: Boolean) = nativeGpuDetach(handle, contextLost)
    fun resize(width: Int, height: Int) = nativeResize(handle, width, height)

    /** Returns [DRAW_AGAIN] and [DRAW_PRESENT] bits; the update kind with [updateOf]. */
    fun draw(frameTimeNs: Long): Int = nativeDraw(handle, frameTimeNs)

    // Main thread.
    fun touch(count: Int, ids: IntArray, xy: FloatArray, timeNs: Long, cancelled: Boolean) =
        nativeTouch(handle, count, ids, xy, timeNs, cancelled)

    fun setPaged(paged: Boolean) = nativeSetPaged(handle, paged)

    /** spreads: 0 one page, 1 two pages, 2 two pages with the cover alone. Keeps the page being read. */
    fun setLayout(horizontal: Boolean, spreads: Int, rightToLeft: Boolean) =
        nativeSetLayout(handle, horizontal, spreads, rightToLeft)
    fun setTapTurns(on: Boolean) = nativeSetTapTurns(handle, on)
    fun turn(delta: Int) = nativeTurn(handle, delta)
    fun goToPage(page: Int) = nativeGoToPage(handle, page)

    /** A point of a page (y from its top, 0..1 of its height) at the top of the screen; paged, the page. */
    fun goTo(page: Int, y: Float) = nativeGoTo(handle, page, y)

    /** The open document's outline (empty when it has none). Off the main thread: it waits for a frame. */
    fun outline(): Outline = synchronized(life) {
        val o = if (handle != 0L) nativeOutline(handle) else 0L
        if (o == 0L) return Outline.EMPTY
        try {
            val titles = nativeOutlineStrings(o, false)
            val labels = nativeOutlineStrings(o, true)
            val ints = nativeOutlineInts(o)
            val ys = nativeOutlineYs(o)
            val items = titles.indices.map { i ->
                OutlineItem(
                    title = String(titles[i], Charsets.UTF_8),
                    label = String(labels[i], Charsets.UTF_8),
                    depth = ints[i * 5],
                    parent = ints[i * 5 + 1],
                    childCount = ints[i * 5 + 2],
                    open = ints[i * 5 + 3] != 0,
                    page = ints[i * 5 + 4],
                    y = ys[i],
                )
            }
            Outline(o, items)
        } catch (e: Throwable) {
            nativeOutlineClose(o)
            throw e
        }
    }

    /** The item of the section being read, or -1. Off the main thread: it waits for a frame. */
    fun currentSection(outline: Outline): Int = synchronized(life) {
        synchronized(outline) { if (handle == 0L || outline.handle == 0L) -1 else nativeOutlineCurrent(handle, outline.handle) }
    }
    val currentPage: Int get() = nativeCurrentPage(handle)
    fun fit() = nativeFit(handle)
    fun zoomBy(factor: Float) = nativeZoomBy(handle, factor)

    /** Zoom around a point of the view, in pixels (Ctrl with the wheel). */
    fun zoomAt(factor: Float, x: Float, y: Float) = nativeZoomAt(handle, factor, x, y)

    /** Moves the view by pixels, positive towards the right and the bottom of the document. */
    fun scroll(dx: Float, dy: Float) = nativeScroll(handle, dx, dy)
    fun setDisplay(
        epaper: Boolean,
        fullRefreshEvery: Int,
        flash: Boolean,
        textDarkness: Float,
        saturation: Float,
        previewMs: Int = 0,
        background: Int = 0,
    ) = nativeSetDisplay(handle, epaper, fullRefreshEvery, flash, textDarkness, saturation, previewMs, background)
    fun refresh(full: Boolean) = nativeRefresh(handle, full)

    fun stats(out: FloatArray) = nativeStats(handle, out)

    /** Memory pressure (1 moderate or in the background, 2 critical): frees what the screen does not show. */
    fun trim(level: Int) {
        if (trimmer.isShutdown) return
        trimmer.execute {
            // May wait for a tile render: never on the UI thread. The lock keeps the canvas alive meanwhile.
            synchronized(life) { if (handle != 0L) nativeTrim(handle, level) }
        }
    }

    /** After the render thread has stopped. */
    fun release() {
        synchronized(life) {
            if (handle != 0L) nativeDestroy(handle)
            handle = 0L
        }
        trimmer.shutdown()
    }

    @Suppress("unused") // called from native code
    private fun requestFrame() {
        onFrameRequested?.invoke()
    }

    @Suppress("unused") // called from native code
    private fun onEvent(kind: Int, value: Int) {
        when (kind) {
            EVENT_MENU -> onMenu?.invoke()
            EVENT_PAGE -> onPage?.invoke(value)
        }
    }

    private external fun nativeCreate(density: Float, cacheBytes: Long): Long
    private external fun nativeDestroy(handle: Long)
    private external fun nativeOpenFd(handle: Long, fd: Int): Int
    private external fun nativePageCount(handle: Long): Int
    private external fun nativeGpuAttach(handle: Long, contextLost: Boolean): Int
    private external fun nativeGpuDetach(handle: Long, contextLost: Boolean)
    private external fun nativeResize(handle: Long, width: Int, height: Int)
    private external fun nativeDraw(handle: Long, frameTimeNs: Long): Int
    private external fun nativeTouch(handle: Long, count: Int, ids: IntArray, xy: FloatArray, timeNs: Long, cancelled: Boolean)
    private external fun nativeSetPaged(handle: Long, paged: Boolean)
    private external fun nativeSetLayout(handle: Long, horizontal: Boolean, spreads: Int, rightToLeft: Boolean)
    private external fun nativeSetTapTurns(handle: Long, on: Boolean)
    private external fun nativeTurn(handle: Long, delta: Int)
    private external fun nativeGoToPage(handle: Long, page: Int)
    private external fun nativeCurrentPage(handle: Long): Int
    private external fun nativeFit(handle: Long)
    private external fun nativeTrim(handle: Long, level: Int)
    private external fun nativeZoomBy(handle: Long, factor: Float)
    private external fun nativeZoomAt(handle: Long, factor: Float, x: Float, y: Float)
    private external fun nativeScroll(handle: Long, dx: Float, dy: Float)
    private external fun nativeSetDisplay(handle: Long, epaper: Boolean, fullEvery: Int, flash: Boolean, darkness: Float, saturation: Float, previewMs: Int, background: Int)
    private external fun nativeRefresh(handle: Long, full: Boolean)
    private external fun nativeStats(handle: Long, out: FloatArray)
    private external fun nativeGoTo(handle: Long, page: Int, y: Float)
    private external fun nativeOutline(handle: Long): Long
    private external fun nativeOutlineCurrent(handle: Long, outline: Long): Int

    companion object {
        const val STATUS_OK = 0
        const val STATUS_PASSWORD = 4
        const val STATS_SIZE = 19

        const val DRAW_AGAIN = 1
        const val DRAW_PRESENT = 2
        const val UPDATE_NORMAL = 0
        const val UPDATE_FAST = 1
        const val UPDATE_QUALITY = 2
        const val UPDATE_FULL = 3

        fun updateOf(drawResult: Int): Int = (drawResult shr 2) and 3

        private const val EVENT_MENU = 1
        private const val EVENT_PAGE = 2

        @JvmStatic private external fun nativeOutlineClose(outline: Long)
        @JvmStatic private external fun nativeOutlineStrings(outline: Long, labels: Boolean): Array<ByteArray>
        @JvmStatic private external fun nativeOutlineInts(outline: Long): IntArray
        @JvmStatic private external fun nativeOutlineYs(outline: Long): FloatArray

        internal fun closeOutline(outline: Long) = nativeOutlineClose(outline)

        /** Loads the native library (done by the first use of this class). */
        fun ensureLoaded() = Unit

        init {
            System.loadLibrary("lpr_jni")
        }
    }
}

/** One section of a document's outline, in pre-order: children follow their parent. */
class OutlineItem(
    val title: String,
    val label: String, // the target page's label or number; "" when the item leads nowhere
    val depth: Int,
    val parent: Int,
    val childCount: Int,
    val open: Boolean, // expanded by default
    val page: Int, // 0-based; -1 when the item leads nowhere in this document
    val y: Float, // target below the top of the page, 0..1 of its height
)

/** A copy of a document's outline; [close] frees the native part, which tracks the section being read. */
class Outline internal constructor(handle: Long, val items: List<OutlineItem>) : AutoCloseable {
    internal var handle: Long = handle
        private set

    override fun close() {
        synchronized(this) {
            if (handle != 0L) NativeCanvas.closeOutline(handle)
            handle = 0L
        }
    }

    companion object {
        val EMPTY = Outline(0L, emptyList())
    }
}
