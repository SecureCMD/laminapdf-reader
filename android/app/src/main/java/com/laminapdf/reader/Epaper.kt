// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.os.Build
import android.util.Log
import android.view.Surface

/**
 * E-paper screens: detection, and the panel's update modes where the device offers them. Without a panel
 * interface the canvas does full refreshes itself, with a black frame before the page.
 */
object Epaper {
    /** The device has an e-paper screen. */
    val detected: Boolean by lazy { Build.MANUFACTURER.equals("ONYX", ignoreCase = true) }

    /** The e-paper screen has a colour filter (the colour models are named with a trailing C or "Color"). */
    val colorDetected: Boolean by lazy { detected && Regex("(?i:color)|C(Pro)?$").containsMatchIn(Build.MODEL.replace(" ", "")) }

    /** Update modes for the canvas's frames, or null. */
    val panel: BooxPanel? by lazy { if (detected) BooxPanel.create() else null }

    /** Debug builds: preview interval (0 = default) and fast mode name, for trials on a device. */
    data class Tuning(val previewMs: Int = 0, val fastMode: String? = null)

    var tuning = Tuning()
        set(value) {
            field = value
            panel?.setFast(value.fastMode)
        }
}

/** BOOX firmware: each frame carries its update mode (fast preview, quality, full refresh). */
class BooxPanel private constructor() {
    /** Render thread, just before the frame is queued on the surface. */
    fun mark(surface: Surface, width: Int, height: Int, update: Int): Boolean =
        nativeMark(surface, width, height, update)

    /** Fast mode for previews: A2P (default), A2Q, GU or DU. */
    fun setFast(name: String?) {
        val mode = name ?: "A2P"
        val ok = nativeSetFast(FAST_MODES.indexOf(mode).coerceAtLeast(1))
        Log.i("LaminaReader", "BOOX fast mode $mode: ${if (ok) "set" else "unavailable"}")
    }

    companion object {
        private val FAST_MODES = listOf("A2Q", "A2P", "GU", "DU")

        fun create(): BooxPanel? {
            val ok = try {
                NativeCanvas.ensureLoaded()
                nativeInit()
            } catch (e: Throwable) {
                false
            }
            Log.i("LaminaReader", "BOOX update modes: ${if (ok) "available" else "unavailable"}")
            return if (ok) BooxPanel() else null
        }

        @JvmStatic private external fun nativeInit(): Boolean
        @JvmStatic private external fun nativeSetFast(index: Int): Boolean
        @JvmStatic private external fun nativeMark(surface: Surface, width: Int, height: Int, update: Int): Boolean
    }
}
