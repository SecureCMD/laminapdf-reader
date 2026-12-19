// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.Context
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

/** Reading settings of this device, kept in its preferences. Observable from Compose. */
class ReaderSettings(context: Context) {
    private val prefs = context.getSharedPreferences("reader", Context.MODE_PRIVATE)

    var epaperMode by intPref("epaper_mode", MODE_AUTO)
    var fullRefreshEvery by intPref("full_refresh_every", 8)
    var turnWith by intPref("turn_with", TURN_BOTH)
    var textDarkness by intPref("text_darkness", 1)
    var paged by boolPref("paged", true)
    var showPageNumber by boolPref("show_page_number", true)
    var spreads by intPref("spreads", SPREADS_NONE)
    var horizontal by boolPref("horizontal", false)
    var rightToLeft by boolPref("right_to_left", false)
    var searchMatchCase by boolPref("search_match_case", false)
    var searchWholeWords by boolPref("search_whole_words", false)
    var searchIgnoreAccents by boolPref("search_ignore_accents", true)
    var pageLook by intPref("page_look", LOOK_NORMAL)
    var colorPanelMode by intPref("color_panel_mode", MODE_AUTO)
    var penColor by intPref("pen_color", 0x000000)
    var penWidth by intPref("pen_width", 1)
    var highlighterColor by intPref("highlighter_color", 0xFFD400)
    var highlighterWidth by intPref("highlighter_width", 1)
    var fingerDraws by boolPref("finger_draws", false)

    /** E-paper mode in effect: detected, or forced either way. */
    val epaper: Boolean
        get() = when (epaperMode) {
            MODE_ON -> true
            MODE_OFF -> false
            else -> Epaper.detected
        }

    /** Pages drawn for a colour e-paper panel: detected, or forced either way. */
    val colorPanel: Boolean
        get() = when (colorPanelMode) {
            MODE_ON -> true
            MODE_OFF -> false
            else -> Epaper.colorDetected
        }

    private fun intPref(key: String, default: Int) = object {
        val state = mutableIntStateOf(prefs.getInt(key, default))
        operator fun getValue(owner: Any?, property: Any?): Int = state.intValue
        operator fun setValue(owner: Any?, property: Any?, value: Int) {
            state.intValue = value
            prefs.edit().putInt(key, value).apply()
        }
    }

    private fun boolPref(key: String, default: Boolean) = object {
        val state = mutableStateOf(prefs.getBoolean(key, default))
        operator fun getValue(owner: Any?, property: Any?): Boolean = state.value
        operator fun setValue(owner: Any?, property: Any?, value: Boolean) {
            state.value = value
            prefs.edit().putBoolean(key, value).apply()
        }
    }

    companion object {
        const val MODE_AUTO = 0
        const val MODE_ON = 1
        const val MODE_OFF = 2
        const val TURN_BOTH = 0
        const val TURN_TAPS = 1
        const val TURN_KEYS = 2
        const val SPREADS_NONE = 0
        const val SPREADS_PAIRS = 1
        const val SPREADS_COVER = 2
        const val LOOK_NORMAL = 0
        const val LOOK_SEPIA = 1
        const val LOOK_NIGHT = 2
        /** The sepia page's white. */
        const val SEPIA_PAPER = 0xF4ECD8
    }
}
