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

    var epaperMode by intPref("epaper_mode", MODE_OFF)
    var fullRefreshEvery by intPref("full_refresh_every", 8)
    var turnWith by intPref("turn_with", TURN_BOTH)
    var textDarkness by intPref("text_darkness", 1)
    var paged by boolPref("paged", true)
    var spread by boolPref("spread", false)
    var nightMode by boolPref("night_mode", false)
    /** Search flags: bit 0 match case, bit 1 match diacritics, bit 2 whole words. 0 = insensitive. */
    var searchFlags by intPref("search_flags", 0)
    var brightness by intPref("brightness", 0)
    var showPageNumber by boolPref("show_page_number", true)
    var debugOverlay by boolPref("debug_overlay", false)

    /** E-paper mode in effect: detected, or forced either way. */
    val epaper: Boolean
        get() = when (epaperMode) {
            MODE_ON -> true
            MODE_OFF -> false
            else -> Epaper.detected
        }

    /** Remembered view of one document, keyed by its fingerprint. */
    data class SavedPos(val page: Int, val x: Float, val y: Float, val zoom: Float, val paged: Boolean)

    fun savedPos(fingerprint: String): SavedPos? {
        if (fingerprint.isEmpty()) return null
        val page = prefs.getInt("pos_${fingerprint}_page", -1)
        if (page < 0) return null
        return SavedPos(
            page = page,
            x = prefs.getFloat("pos_${fingerprint}_x", 0f),
            y = prefs.getFloat("pos_${fingerprint}_y", 0f),
            zoom = prefs.getFloat("pos_${fingerprint}_zoom", 0f),
            paged = prefs.getBoolean("pos_${fingerprint}_paged", false),
        )
    }

    /** Forget the remembered view of a document (when it leaves the library). */
    fun clearPos(fingerprint: String) {
        if (fingerprint.isEmpty()) return
        val editor = prefs.edit()
        for (field in listOf("page", "x", "y", "zoom", "paged")) editor.remove("pos_${fingerprint}_$field")
        editor.apply()
    }

    fun savePos(fingerprint: String, page: Int, x: Float, y: Float, zoom: Float, paged: Boolean) {
        if (fingerprint.isEmpty()) return
        prefs.edit()
            .putInt("pos_${fingerprint}_page", page)
            .putFloat("pos_${fingerprint}_x", x)
            .putFloat("pos_${fingerprint}_y", y)
            .putFloat("pos_${fingerprint}_zoom", zoom)
            .putBoolean("pos_${fingerprint}_paged", paged)
            .apply()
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
    }
}
