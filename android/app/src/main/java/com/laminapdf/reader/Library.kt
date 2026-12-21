// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.Intent
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/**
 * The library: a tap on the document picker or on a recent document. Each recent shows its cover (page 0
 * rendered by the platform PdfRenderer), its name, the saved reading progress and when it was last read;
 * a long press asks to remove it.
 */
@Composable
fun Library(
    recents: List<Recent>,
    settings: ReaderSettings,
    onOpen: (Uri) -> Unit,
    onSettings: () -> Unit,
    onDelete: (Recent) -> Unit,
) {
    val context = LocalContext.current
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            // Keep read access across restarts when the provider allows it; when it does not, the document
            // opens for this session and is not kept in the library.
            try {
                context.contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
            } catch (_: SecurityException) {
            }
            onOpen(uri)
        }
    }
    var pendingDelete by remember { mutableStateOf<Recent?>(null) }
    // Covers are decoded once off the main thread, so scrolling the list only draws ready bitmaps.
    var covers by remember { mutableStateOf<Map<String, ImageBitmap>>(emptyMap()) }
    val coverKeys = recents.map { "${it.fingerprint}:${it.lastOpened}" }
    LaunchedEffect(coverKeys) {
        covers = withContext(Dispatchers.IO) {
            val out = HashMap<String, ImageBitmap>()
            for (r in recents) Covers.load(context, r.fingerprint)?.let { out[r.fingerprint] = it.asImageBitmap() }
            out
        }
    }
    // The saved page of each document, read once per list change (returning from the viewer refreshes it).
    val progress = remember(recents) {
        HashMap<String, Int>().also { out ->
            for (r in recents) out[r.fingerprint] = settings.savedPos(r.fingerprint)?.page ?: 0
        }
    }

    Column(Modifier.fillMaxSize().safeDrawingPadding()) {
        Row(
            Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                stringResource(R.string.library),
                Modifier.weight(1f),
                color = MaterialTheme.colorScheme.onSurface,
                style = MaterialTheme.typography.titleLarge,
            )
            if (recents.isNotEmpty()) {
                Button(onClick = { picker.launch(arrayOf("application/pdf")) }) {
                    Text(stringResource(R.string.open_file))
                }
                Spacer(Modifier.width(8.dp))
            }
            TextButton(onClick = onSettings) { Text(stringResource(R.string.settings)) }
        }
        if (recents.isEmpty()) {
            Column(
                Modifier.fillMaxSize().padding(24.dp),
                verticalArrangement = Arrangement.Center,
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Text(stringResource(R.string.home_hint))
                Spacer(Modifier.height(24.dp))
                Button(onClick = { picker.launch(arrayOf("application/pdf")) }) {
                    Text(stringResource(R.string.open_file))
                }
            }
        } else {
            LazyColumn(Modifier.fillMaxSize()) {
                items(recents, key = { it.fingerprint }) { recent ->
                    RecentCard(
                        recent = recent,
                        cover = covers[recent.fingerprint],
                        savedPage = progress[recent.fingerprint] ?: 0,
                        onClick = { onOpen(Uri.parse(recent.uri)) },
                        onLongClick = { pendingDelete = recent },
                    )
                }
            }
        }
    }
    pendingDelete?.let { target ->
        AlertDialog(
            onDismissRequest = { pendingDelete = null },
            title = { Text(stringResource(R.string.remove_recent)) },
            text = { Text(target.name) },
            confirmButton = {
                TextButton(onClick = { onDelete(target); pendingDelete = null }) { Text(stringResource(R.string.remove)) }
            },
            dismissButton = { TextButton(onClick = { pendingDelete = null }) { Text(stringResource(R.string.cancel)) } },
        )
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun RecentCard(recent: Recent, cover: ImageBitmap?, savedPage: Int, onClick: () -> Unit, onLongClick: () -> Unit) {
    val cs = MaterialTheme.colorScheme
    Column(Modifier.fillMaxWidth()) {
        Row(
            Modifier.fillMaxWidth().combinedClickable(onClick = onClick, onLongClick = onLongClick)
                .padding(horizontal = 16.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Box(Modifier.width(72.dp).height(96.dp).background(cs.surfaceVariant), contentAlignment = Alignment.Center) {
                if (cover != null) {
                    Image(
                        cover,
                        contentDescription = null,
                        contentScale = ContentScale.Crop,
                        modifier = Modifier.fillMaxSize(),
                    )
                } else {
                    Text(
                        recent.name.take(1).uppercase(),
                        color = cs.onSurfaceVariant,
                        fontSize = 28.sp,
                        fontWeight = FontWeight.Medium,
                    )
                }
            }
            Column(Modifier.weight(1f).padding(start = 16.dp)) {
                Text(
                    recent.name,
                    color = cs.onSurface,
                    fontSize = 17.sp,
                    fontWeight = FontWeight.Medium,
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                )
                if (recent.pageCount > 0) {
                    val page = (savedPage.coerceAtLeast(0) + 1).coerceAtMost(recent.pageCount)
                    Text(
                        stringResource(R.string.recent_progress, page, recent.pageCount),
                        color = cs.onSurfaceVariant,
                        fontSize = 14.sp,
                    )
                }
                Text(relativeTime(recent.lastOpened), color = cs.onSurfaceVariant, fontSize = 13.sp)
            }
        }
        Box(Modifier.fillMaxWidth().height(1.dp).background(cs.outlineVariant))
    }
}

@Composable
private fun relativeTime(time: Long): String {
    val minutes = ((System.currentTimeMillis() - time) / 60_000L).coerceAtLeast(0)
    return when {
        minutes < 1 -> stringResource(R.string.just_now)
        minutes < 60 -> stringResource(R.string.minutes_ago, minutes)
        minutes < 24 * 60 -> stringResource(R.string.hours_ago, minutes / 60)
        else -> stringResource(R.string.days_ago, minutes / (24 * 60))
    }
}
