// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.os.Build

/**
 * E-paper screens. Only public platform information is used: the panel keeps choosing its own update
 * modes (set per app in the device's e-paper settings), and full refreshes are done by the canvas itself
 * with a black frame before the page.
 */
object Epaper {
    private val makers = setOf("onyx")

    /** The device has an e-paper screen. */
    val detected: Boolean by lazy { Build.MANUFACTURER.lowercase() in makers }
}
