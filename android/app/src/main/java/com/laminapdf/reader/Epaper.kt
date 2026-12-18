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

    /** Update modes for the canvas's frames, or null. */
    val panel: BooxPanel? by lazy { if (detected) BooxPanel.create() else null }
}

/** BOOX firmware: each frame carries its update mode (fast preview, quality, full refresh). */
class BooxPanel private constructor() {
    /** Render thread, just before the frame is queued on the surface. */
    fun mark(surface: Surface, width: Int, height: Int, update: Int): Boolean =
        nativeMark(surface, width, height, update)

    companion object {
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
        @JvmStatic private external fun nativeMark(surface: Surface, width: Int, height: Int, update: Int): Boolean
    }
}
