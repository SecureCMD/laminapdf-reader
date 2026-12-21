// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.pdf.PdfRenderer
import android.net.Uri
import android.util.LruCache
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.math.roundToInt

/** A recently opened document: its identity, where to reopen it, its name and its progress. */
data class Recent(
    val fingerprint: String,
    val uri: String,
    val name: String,
    val pageCount: Int,
    val lastOpened: Long,
    val coverPath: String,
)

/** The library: recent documents in SharedPreferences("recents") as JSON, newest first, at most [MAX]. */
class RecentsStore(context: Context) {
    private val prefs = context.getSharedPreferences("recents", Context.MODE_PRIVATE)
    private val coverDir = File(context.filesDir, "covers")

    /** The recent documents, newest first. */
    var items by mutableStateOf<List<Recent>>(emptyList())
        private set

    init {
        items = read()
    }

    /** Adds or moves a document to the front; past [MAX] the oldest leaves and its cover is deleted. */
    fun record(recent: Recent) {
        val kept = items.filter { it.fingerprint != recent.fingerprint }.toMutableList()
        kept.add(0, recent)
        while (kept.size > MAX) {
            val dropped = kept.removeAt(kept.size - 1)
            if (dropped.coverPath.isNotEmpty()) File(dropped.coverPath).delete()
        }
        write(kept)
    }

    /** Removes a document from the library with its cover. */
    fun remove(fingerprint: String) {
        val entry = items.firstOrNull { it.fingerprint == fingerprint } ?: return
        if (entry.coverPath.isNotEmpty()) File(entry.coverPath).delete()
        Covers.evict(fingerprint)
        write(items.filter { it.fingerprint != fingerprint })
    }

    /** Where the covers of this app live. */
    fun coverDir(): File = coverDir

    private fun read(): List<Recent> {
        val text = prefs.getString("items", null) ?: return emptyList()
        val out = ArrayList<Recent>()
        try {
            val array = JSONArray(text)
            for (i in 0 until array.length()) {
                val o = array.optJSONObject(i) ?: continue
                val fingerprint = o.optString("fingerprint", "")
                val uri = o.optString("uri", "")
                if (fingerprint.isEmpty() || uri.isEmpty()) continue
                out += Recent(
                    fingerprint = fingerprint,
                    uri = uri,
                    name = o.optString("name", ""),
                    pageCount = o.optInt("pageCount", 0),
                    lastOpened = o.optLong("lastOpened", 0L),
                    coverPath = o.optString("coverPath", ""),
                )
            }
        } catch (_: Exception) {
            return emptyList()  // damaged JSON: an empty library rather than a crash
        }
        return out.sortedByDescending { it.lastOpened }.take(MAX)
    }

    private fun write(list: List<Recent>) {
        val array = JSONArray()
        for (r in list) {
            array.put(
                JSONObject()
                    .put("fingerprint", r.fingerprint)
                    .put("uri", r.uri)
                    .put("name", r.name)
                    .put("pageCount", r.pageCount)
                    .put("lastOpened", r.lastOpened)
                    .put("coverPath", r.coverPath),
            )
        }
        prefs.edit().putString("items", array.toString()).apply()
        items = list
    }

    companion object {
        const val MAX = 20
    }
}

/** Covers of the recent documents: page 0 rendered with the platform PdfRenderer, cached as JPEG. */
object Covers {
    private const val WIDTH = 256
    private val cache = object : LruCache<String, Bitmap>(8 * 1024 * 1024) {
        override fun sizeOf(key: String, value: Bitmap): Int = value.byteCount
    }

    fun path(context: Context, fingerprint: String): File = File(File(context.filesDir, "covers"), "$fingerprint.jpg")

    /** Renders the cover if there is none yet. Off the main thread; false when the file cannot be rendered. */
    fun render(context: Context, uri: Uri, fingerprint: String): Boolean {
        val file = path(context, fingerprint)
        if (file.exists() && file.length() > 0) return true
        return try {
            file.parentFile?.mkdirs()
            val pfd = openDescriptor(context, uri) ?: return false
            val ok = pfd.use { fd ->
                val renderer = PdfRenderer(fd)
                try {
                    if (renderer.pageCount <= 0) return@use false
                    val page = renderer.openPage(0)
                    try {
                        val height = maxOf(1, (WIDTH.toFloat() * page.height / page.width).roundToInt())
                        val bitmap = Bitmap.createBitmap(WIDTH, height, Bitmap.Config.ARGB_8888)
                        bitmap.eraseColor(android.graphics.Color.WHITE)
                        page.render(bitmap, null, null, PdfRenderer.Page.RENDER_MODE_FOR_DISPLAY)
                        file.outputStream().use { bitmap.compress(Bitmap.CompressFormat.JPEG, 80, it) }
                        bitmap.recycle()
                        true
                    } finally {
                        page.close()
                    }
                } finally {
                    renderer.close()
                }
            }
            ok
        } catch (_: Throwable) {
            file.delete()
            false  // damaged or encrypted: the library shows a placeholder instead
        }
    }

    /** The cached cover, decoded (call off the main thread); null when the document has none. */
    fun load(context: Context, fingerprint: String): Bitmap? {
        cache.get(fingerprint)?.let { return it }
        val file = path(context, fingerprint)
        if (!file.exists()) return null
        val bitmap = BitmapFactory.decodeFile(file.absolutePath) ?: return null
        cache.put(fingerprint, bitmap)
        return bitmap
    }

    fun evict(fingerprint: String) {
        cache.remove(fingerprint)
    }
}
