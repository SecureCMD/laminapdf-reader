// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.Context
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import org.json.JSONArray
import org.json.JSONObject

/** A remembered reading position of a document: its page, point and zoom. */
data class Bookmark(
    val page: Int,
    val x: Float,
    val y: Float,
    val zoom: Float,
    val label: String,  // the page's label ("iv", "A-3") or its number when the document has none
    val time: Long,     // when it was created, milliseconds since the epoch; the oldest leaves first
)

/** Bookmarks of the open document: JSON in the reader preferences, keyed by the document's fingerprint. */
class Bookmarks(context: Context) {
    private val prefs = context.getSharedPreferences("reader", Context.MODE_PRIVATE)
    private var fingerprint = ""

    /** The open document's bookmarks, by page. */
    var items by mutableStateOf<List<Bookmark>>(emptyList())
        private set

    /** Switches to a document (empty: none) and loads its bookmarks, capped to the newest [MAX]. */
    fun open(fingerprint: String) {
        this.fingerprint = fingerprint
        val loaded = read(fingerprint)
        items = if (loaded.size > MAX) write(fingerprint, loaded) else loaded
    }

    fun close() {
        fingerprint = ""
        items = emptyList()
    }

    fun has(page: Int): Boolean = items.any { it.page == page }

    /** One bookmark per page: a page that already has one loses it. */
    fun toggle(bookmark: Bookmark) {
        if (fingerprint.isEmpty()) return
        if (has(bookmark.page)) remove(bookmark.page) else put(bookmark)
    }

    fun put(bookmark: Bookmark) {
        if (fingerprint.isEmpty()) return
        items = write(fingerprint, items.filter { it.page != bookmark.page } + bookmark)
    }

    fun remove(page: Int) {
        if (fingerprint.isEmpty()) return
        items = write(fingerprint, items.filter { it.page != page })
    }

    private fun read(fp: String): List<Bookmark> {
        val out = ArrayList<Bookmark>()
        if (fp.isEmpty()) return out
        val text = prefs.getString("bookmarks_$fp", null) ?: return out
        try {
            val array = JSONArray(text)
            for (i in 0 until array.length()) {
                val o = array.optJSONObject(i) ?: continue
                val page = o.optInt("page", -1)
                if (page < 0) continue
                out += Bookmark(
                    page = page,
                    x = o.optDouble("x", 0.0).toFloat(),
                    y = o.optDouble("y", 0.0).toFloat(),
                    zoom = o.optDouble("zoom", 0.0).toFloat(),
                    label = o.optString("label", ""),
                    time = o.optLong("time", 0L),
                )
            }
        } catch (_: Exception) {
            return emptyList()  // damaged JSON: drop this document's bookmarks instead of crashing
        }
        return out.sortedBy { it.page }
    }

    /** Saves and returns the list: one per page, at most [MAX] (the oldest gives way to a new one). */
    private fun write(fp: String, list: List<Bookmark>): List<Bookmark> {
        var kept = list.distinctBy { it.page }
        if (kept.size > MAX) kept = kept.sortedByDescending { it.time }.take(MAX)
        kept = kept.sortedBy { it.page }
        val array = JSONArray()
        for (b in kept) {
            array.put(
                JSONObject()
                    .put("page", b.page)
                    .put("x", b.x.toDouble())
                    .put("y", b.y.toDouble())
                    .put("zoom", b.zoom.toDouble())
                    .put("label", b.label)
                    .put("time", b.time),
            )
        }
        prefs.edit().putString("bookmarks_$fp", array.toString()).apply()
        return kept
    }

    companion object {
        const val MAX = 200
    }
}
