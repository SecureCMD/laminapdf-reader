// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.os.Handler
import android.os.Looper
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.UUID
import java.util.concurrent.Executors

/** A document opened before: where its file is, what it is, and where reading stopped. */
data class Recent(
    val id: String,
    val uri: String,
    val name: String,
    val pages: Int,
    val fingerprint: String,
    val page: Int,
    val y: Float,
    val opened: Long,
    val pinned: Boolean,
)

/**
 * The recent documents, kept in the app's own storage. An entry is found again by its document's fingerprint,
 * so a moved or renamed copy resumes where reading stopped. Main thread; the file is written on a worker.
 */
class Recents(context: Context) {
    private val app = context.applicationContext
    private val file = File(app.filesDir, "recents.json")
    private val writer = Executors.newSingleThreadExecutor()
    private val list = mutableStateListOf<Recent>()

    /** Ids of entries whose file could not be read at the last check. */
    val unavailable = mutableStateMapOf<String, Boolean>()

    /** Pinned first, then the most recently opened. */
    val shown: List<Recent> get() = list.sortedWith(compareByDescending<Recent> { it.pinned }.thenByDescending { it.opened })

    init {
        runCatching {
            val a = JSONArray(file.readText())
            for (i in 0 until a.length()) {
                val o = a.getJSONObject(i)
                list += Recent(
                    o.getString("id"), o.getString("uri"), o.getString("name"), o.optInt("pages"),
                    o.optString("fingerprint"), o.optInt("page"), o.optDouble("y", 0.0).toFloat(),
                    o.optLong("opened"), o.optBoolean("pinned"),
                )
            }
        }
    }

    /**
     * A document was opened: its entry moves to the front (a new one is made the first time). Returns the entry,
     * whose page and y are the place to resume (the start for a document not seen before).
     */
    fun opened(uri: Uri, name: String, pages: Int, fingerprint: String, thumbnails: Thumbnails): Recent {
        val key = uri.toString()
        val i = list.indexOfFirst { fingerprint.isNotEmpty() && it.fingerprint == fingerprint }
            .takeIf { it >= 0 } ?: list.indexOfFirst { it.uri == key }
        val before = list.getOrNull(i)
        if (before != null && before.fingerprint != fingerprint) thumbnails.forget(before.id)  // other bytes now
        val entry = Recent(
            id = before?.id ?: UUID.randomUUID().toString(),
            uri = key,
            name = name,
            pages = pages,
            fingerprint = fingerprint,
            page = if (before?.fingerprint == fingerprint) before.page else 0,
            y = if (before?.fingerprint == fingerprint) before.y else 0f,
            opened = System.currentTimeMillis(),
            pinned = before?.pinned ?: false,
        )
        if (i >= 0) list[i] = entry else list += entry
        unavailable.remove(entry.id)
        // Unpinned entries beyond the limit go, the oldest first.
        val extra = list.filter { !it.pinned }.sortedByDescending { it.opened }.drop(LIMIT)
        for (r in extra) forget(r, thumbnails, save = false)
        save()
        return entry
    }

    /** Where reading is in the document with this fingerprint. */
    fun read(fingerprint: String, page: Int, y: Float) {
        val i = list.indexOfFirst { it.fingerprint == fingerprint }
        if (i < 0 || (list[i].page == page && list[i].y == y)) return
        list[i] = list[i].copy(page = page, y = y)
        save()
    }

    /**
     * The document's bytes changed under its entry (its ink was saved, or a newer version was opened in place):
     * the entry follows the new fingerprint and keeps its place; its picture is drawn again.
     */
    fun moved(old: String, new: String, thumbnails: Thumbnails) {
        if (old.isEmpty() || new.isEmpty() || old == new) return
        val entry = list.firstOrNull { it.fingerprint == old } ?: return
        list.removeAll { it.fingerprint == new && it.id != entry.id }
        list[list.indexOf(entry)] = entry.copy(fingerprint = new)
        thumbnails.forget(entry.id)
        save()
    }

    fun pin(r: Recent, on: Boolean) {
        val i = list.indexOfFirst { it.id == r.id }
        if (i < 0) return
        list[i] = list[i].copy(pinned = on)
        save()
    }

    fun forget(r: Recent, thumbnails: Thumbnails, save: Boolean = true) {
        list.removeAll { it.id == r.id }
        unavailable.remove(r.id)
        thumbnails.forget(r.id)
        val uri = Uri.parse(r.uri)
        val rw = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
        runCatching { app.contentResolver.releasePersistableUriPermission(uri, rw) }.onFailure {
            runCatching { app.contentResolver.releasePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION) }
        }
        if (save) save()
    }

    /** Looks for every entry's file (off the main thread) and marks the ones that cannot be read. */
    suspend fun check() {
        val entries = list.toList()
        val missing = withContext(Dispatchers.IO) {
            entries.filter { r -> openDescriptor(app, Uri.parse(r.uri))?.use { true } != true }.map { it.id }.toSet()
        }
        for (r in entries) if (r.id in missing) unavailable[r.id] = true else unavailable.remove(r.id)
    }

    private fun save() {
        val a = JSONArray()
        for (r in list) {
            a.put(
                JSONObject().put("id", r.id).put("uri", r.uri).put("name", r.name).put("pages", r.pages)
                    .put("fingerprint", r.fingerprint).put("page", r.page).put("y", r.y.toDouble())
                    .put("opened", r.opened).put("pinned", r.pinned),
            )
        }
        val text = a.toString()
        writer.execute {
            val tmp = File(file.path + ".tmp")
            runCatching { tmp.writeText(text); tmp.renameTo(file) }
        }
    }

    companion object {
        private const val LIMIT = 60

        /**
         * Keeps the right to read a picked file after the app restarts (only for files from the system picker), and
         * to write it (ink is saved into it) where the provider allows.
         */
        fun keepAccess(context: Context, uri: Uri) {
            if (uri.scheme != "content") return
            val rw = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
            runCatching { context.contentResolver.takePersistableUriPermission(uri, rw) }.onFailure {
                runCatching { context.contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION) }
            }
        }
    }
}

/**
 * First-page pictures of recent documents, drawn by the core on a worker and kept as files in the cache folder
 * (the system may delete them; they are drawn again when needed).
 */
class Thumbnails(context: Context) {
    private val app = context.applicationContext
    private val dir = File(app.cacheDir, "thumbnails")
    private val images = mutableStateMapOf<String, ImageBitmap>()
    private val pending = mutableSetOf<String>()
    private val worker = Executors.newSingleThreadExecutor()
    private val main = Handler(Looper.getMainLooper())

    private fun file(id: String) = File(dir, "$id.jpg")

    /** The picture if it is ready; otherwise starts drawing it and publishes it when done. Main thread. */
    fun image(r: Recent, widthPx: Int): ImageBitmap? {
        images[r.id]?.let { return it }
        if (!pending.add(r.id)) return null
        val id = r.id
        val uri = Uri.parse(r.uri)
        worker.execute {
            val f = file(id)
            val bitmap = BitmapFactory.decodeFile(f.path) ?: openDescriptor(app, uri)?.use { pfd ->
                NativeCanvas.thumbnail(pfd.fd, widthPx)
            }?.also { b ->
                dir.mkdirs()
                runCatching { f.outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 85, it) } }
            }
            main.post {
                pending.remove(id)
                if (bitmap != null) images[id] = bitmap.asImageBitmap()
            }
        }
        return null
    }

    fun forget(id: String) {
        images.remove(id)
        worker.execute { file(id).delete() }
    }
}

private val TileWidth = 150.dp

/** Home: the recents grid and one Open action. */
@OptIn(ExperimentalFoundationApi::class)
@Composable
fun Library(recents: Recents, thumbnails: Thumbnails, onOpen: (Uri) -> Unit, onSettings: () -> Unit) {
    val context = LocalContext.current
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let { Recents.keepAccess(context, it); onOpen(it) }
    }
    val open = { picker.launch(arrayOf("application/pdf")) }
    var missing by remember { mutableStateOf<Recent?>(null) }
    LaunchedEffect(Unit) { recents.check() }
    val shown = recents.shown
    Column(Modifier.fillMaxSize().safeDrawingPadding()) {
        Row(Modifier.fillMaxWidth().padding(start = 24.dp, end = 12.dp, top = 12.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.recent), Modifier.weight(1f), style = MaterialTheme.typography.headlineSmall)
            TextButton(onClick = onSettings) { Text(stringResource(R.string.epaper)) }
            if (shown.isNotEmpty()) Button(onClick = open) { Text(stringResource(R.string.open)) }
        }
        if (shown.isEmpty()) {
            Column(
                Modifier.fillMaxSize().padding(24.dp),
                verticalArrangement = Arrangement.Center,
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Text(stringResource(R.string.no_recent), style = MaterialTheme.typography.titleMedium)
                Text(stringResource(R.string.home_hint), Modifier.padding(top = 8.dp, bottom = 24.dp))
                Button(onClick = open) { Text(stringResource(R.string.open_file)) }
            }
        } else {
            val widthPx = with(LocalDensity.current) { TileWidth.roundToPx() }
            LazyVerticalGrid(
                columns = GridCells.Adaptive(TileWidth),
                contentPadding = PaddingValues(24.dp),
                horizontalArrangement = Arrangement.spacedBy(20.dp),
                verticalArrangement = Arrangement.spacedBy(24.dp),
            ) {
                items(shown, key = { it.id }) { r ->
                    var menu by remember { mutableStateOf(false) }
                    val gone = recents.unavailable[r.id] == true
                    Box {
                        Column(
                            Modifier.combinedClickable(
                                onClick = { if (gone) missing = r else onOpen(Uri.parse(r.uri)) },
                                onLongClick = { menu = true },
                            ),
                        ) {
                            Surface(
                                Modifier.fillMaxWidth().aspectRatio(0.75f),
                                shape = RoundedCornerShape(6.dp),
                                color = MaterialTheme.colorScheme.surfaceVariant,
                                tonalElevation = 1.dp,
                            ) {
                                Box(contentAlignment = Alignment.Center) {
                                    val image = if (gone) null else thumbnails.image(r, widthPx)
                                    if (image != null) {
                                        Image(image, null, Modifier.fillMaxSize(), contentScale = ContentScale.Fit)
                                    } else {
                                        Text("PDF", style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
                                    }
                                }
                            }
                            Text(
                                (if (r.pinned) "• " else "") + r.name,
                                Modifier.padding(top = 8.dp),
                                style = MaterialTheme.typography.bodyMedium,
                                maxLines = 2,
                                overflow = TextOverflow.Ellipsis,
                            )
                            Text(
                                if (gone) stringResource(R.string.unavailable) else stringResource(R.string.page_of, r.page + 1, r.pages),
                                style = MaterialTheme.typography.bodySmall,
                                color = if (gone) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                        DropdownMenu(menu, onDismissRequest = { menu = false }) {
                            DropdownMenuItem(
                                text = { Text(stringResource(if (r.pinned) R.string.unpin else R.string.pin)) },
                                onClick = { menu = false; recents.pin(r, !r.pinned) },
                            )
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.remove_from_recent)) },
                                onClick = { menu = false; recents.forget(r, thumbnails) },
                            )
                        }
                    }
                }
            }
        }
    }
    missing?.let { r ->
        AlertDialog(
            modifier = Modifier.dialogEdge(),
            onDismissRequest = { missing = null },
            title = { Text(r.name) },
            text = { Text(stringResource(R.string.no_longer_available)) },
            confirmButton = { TextButton(onClick = { missing = null; recents.forget(r, thumbnails) }) { Text(stringResource(R.string.remove_from_recent)) } },
            dismissButton = { TextButton(onClick = { missing = null }) { Text(stringResource(R.string.cancel)) } },
        )
    }
}

// E-paper tokens: four greys, no shadows, no translucency, no motion; targets of at least 64 dp.
private val Ink = Color(0xFF000000)
private val Grey = Color(0xFF555555)
private val Light = Color(0xFFA0A0A0)
private val Paper = Color(0xFFFFFFFF)

/** E-paper home: the recents in pages of tiles (never scrolls); a long press offers pin and remove. */
@Composable
fun EpaperLibrary(recents: Recents, thumbnails: Thumbnails, onOpen: (Uri) -> Unit, onSettings: () -> Unit) {
    val context = LocalContext.current
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let { Recents.keepAccess(context, it); onOpen(it) }
    }
    var chosen by remember { mutableStateOf<Recent?>(null) }
    LaunchedEffect(Unit) { recents.check() }
    val all = recents.shown
    BoxWithConstraints(Modifier.fillMaxSize().background(Paper).safeDrawingPadding()) {
        val columns = maxOf(2, ((maxWidth - 48.dp) / 200.dp).toInt())
        val tileW = (maxWidth - 48.dp - 24.dp * (columns - 1)) / columns
        val tileH = tileW / 0.75f + 64.dp
        val rows = maxOf(1, ((maxHeight - 72.dp * 2 - 48.dp) / (tileH + 24.dp)).toInt())
        val perPage = columns * rows
        val pages = maxOf(1, (all.size + perPage - 1) / perPage)
        var shown by remember(perPage) { mutableIntStateOf(0) }
        shown = shown.coerceIn(0, pages - 1)
        val widthPx = with(LocalDensity.current) { tileW.roundToPx() }
        Column(Modifier.fillMaxSize()) {
            Row(Modifier.fillMaxWidth().height(72.dp).ruleBelow(), verticalAlignment = Alignment.CenterVertically) {
                Text(
                    stringResource(R.string.library),
                    Modifier.weight(1f).padding(horizontal = 24.dp),
                    color = Ink,
                    fontSize = 22.sp,
                    fontWeight = FontWeight.Medium,
                )
                PanelButton(stringResource(R.string.settings), onSettings)
                PanelButton(stringResource(R.string.open), { picker.launch(arrayOf("application/pdf")) })
            }
            Column(Modifier.weight(1f).padding(24.dp), verticalArrangement = Arrangement.spacedBy(24.dp)) {
                if (all.isEmpty()) {
                    Text(stringResource(R.string.no_recent), color = Ink, fontSize = 20.sp)
                    Text(stringResource(R.string.home_hint), color = Grey, fontSize = 18.sp)
                }
                for (line in all.drop(shown * perPage).take(perPage).chunked(columns)) {
                    Row(horizontalArrangement = Arrangement.spacedBy(24.dp)) {
                        for (r in line) EpaperTile(r, recents.unavailable[r.id] == true, thumbnails, widthPx, Modifier.width(tileW)) {
                            if (it || recents.unavailable[r.id] == true) chosen = r else onOpen(Uri.parse(r.uri))
                        }
                    }
                }
            }
            Row(
                Modifier.fillMaxWidth().height(72.dp).ruleAbove(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                PanelButton("‹", { if (shown > 0) shown-- }, enabled = shown > 0)
                Text(stringResource(R.string.page_of, shown + 1, pages), color = Ink, fontSize = 18.sp)
                PanelButton("›", { if (shown < pages - 1) shown++ }, enabled = shown < pages - 1)
            }
        }
        chosen?.let { r ->
            val gone = recents.unavailable[r.id] == true
            Column(Modifier.align(Alignment.BottomCenter).fillMaxWidth().background(Paper).ruleAbove()) {
                Text(r.name, Modifier.padding(start = 24.dp, end = 24.dp, top = 20.dp), color = Ink, fontSize = 20.sp, fontWeight = FontWeight.Medium)
                if (gone) Text(stringResource(R.string.no_longer_available), Modifier.padding(horizontal = 24.dp), color = Grey, fontSize = 18.sp)
                Row(Modifier.fillMaxWidth().height(72.dp), horizontalArrangement = Arrangement.End) {
                    if (!gone) PanelButton(stringResource(if (r.pinned) R.string.unpin else R.string.pin), { recents.pin(r, !r.pinned); chosen = null })
                    PanelButton(stringResource(R.string.remove), { recents.forget(r, thumbnails); chosen = null }, wide = true)
                    PanelButton(stringResource(R.string.close), { chosen = null })
                }
            }
        }
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun EpaperTile(r: Recent, gone: Boolean, thumbnails: Thumbnails, widthPx: Int, modifier: Modifier, onPress: (long: Boolean) -> Unit) {
    Column(
        modifier.combinedClickable(
            interactionSource = null,
            indication = null,
            onClick = { onPress(false) },
            onLongClick = { onPress(true) },
        ),
    ) {
        Box(Modifier.fillMaxWidth().aspectRatio(0.75f).border(2.dp, if (gone) Light else Ink), contentAlignment = Alignment.Center) {
            val image = if (gone) null else thumbnails.image(r, widthPx)
            if (image != null) {
                Image(image, null, Modifier.fillMaxSize().padding(2.dp).clip(RoundedCornerShape(0.dp)), contentScale = ContentScale.Fit)
            } else {
                Text("PDF", color = Grey, fontSize = 18.sp)
            }
        }
        Text(
            (if (r.pinned) "• " else "") + r.name,
            Modifier.padding(top = 8.dp),
            color = if (gone) Grey else Ink,
            fontSize = 17.sp,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
        Text(
            if (gone) stringResource(R.string.unavailable) else stringResource(R.string.page_of, r.page + 1, r.pages),
            color = Grey,
            fontSize = 15.sp,
        )
    }
}

@Composable
private fun PanelButton(text: String, onClick: () -> Unit, enabled: Boolean = true, wide: Boolean = false) {
    Box(
        Modifier.width(if (wide) 140.dp else 112.dp).fillMaxHeight()
            .clickable(enabled = enabled, interactionSource = null, indication = null, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, color = if (enabled) Ink else Light, fontSize = 20.sp)
    }
}

private fun Modifier.ruleBelow() = drawBehind {
    drawLine(Ink, Offset(0f, size.height - 1f), Offset(size.width, size.height - 1f), 2f)
}

private fun Modifier.ruleAbove() = drawBehind { drawLine(Ink, Offset(0f, 1f), Offset(size.width, 1f), 2f) }
