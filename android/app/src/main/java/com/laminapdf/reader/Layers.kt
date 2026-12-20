/*
 * SPDX-License-Identifier: MPL-2.0
 * Copyright SECURE CODE METADYNAMICS SL
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

package com.laminapdf.reader

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/** The document's layers as it presents them: labels, nested layers with a switch each. */
@Composable
fun LayersDialog(canvas: NativeCanvas, onClose: () -> Unit) {
    var rows by remember { mutableStateOf(canvas.layerRows()) }
    fun set(row: LayerRow, on: Boolean) {
        canvas.setLayer(row.layer, on)
        rows = canvas.layerRows() // a radio-button group may have turned others off
    }
    AlertDialog(
        modifier = Modifier.dialogEdge(),
        onDismissRequest = onClose,
        title = { Text(stringResource(R.string.layers)) },
        text = {
            LazyColumn(Modifier.heightIn(max = 480.dp)) {
                items(rows, key = { it.row }) { row ->
                    val indent = (16 * row.depth).dp
                    if (row.layer < 0) {
                        Text(
                            row.name,
                            Modifier.padding(start = indent, top = 12.dp, bottom = 4.dp),
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            fontWeight = FontWeight.Medium,
                        )
                    } else {
                        Row(
                            Modifier.fillMaxWidth().clickable(enabled = !row.locked) { set(row, !row.visible) }
                                .padding(start = indent, top = 4.dp, bottom = 4.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Text(
                                layerName(row) + if (row.locked) "  🔒" else "",
                                Modifier.weight(1f),
                                maxLines = 2,
                                overflow = TextOverflow.Ellipsis,
                            )
                            Switch(checked = row.visible, onCheckedChange = { set(row, it) }, enabled = !row.locked)
                        }
                    }
                }
            }
        },
        confirmButton = { TextButton(onClick = onClose) { Text(stringResource(R.string.done)) } },
        dismissButton = {
            TextButton(onClick = {
                canvas.resetLayers()
                rows = canvas.layerRows()
            }) { Text(stringResource(R.string.reset)) }
        },
    )
}

@Composable
private fun layerName(row: LayerRow) = row.name.ifEmpty { stringResource(R.string.unnamed_layer) }

private val Ink = Color(0xFF000000)
private val Grey = Color(0xFF555555)
private val Paper = Color(0xFFFFFFFF)
private val Row72 = 72.dp

/** E-paper layers: full screen and paged (never scrolls); a layer's state is a solid or empty box. */
@Composable
fun EpaperLayers(canvas: NativeCanvas, onClose: () -> Unit) {
    var rows by remember { mutableStateOf(canvas.layerRows()) }
    BoxWithConstraints(Modifier.fillMaxSize().background(Paper).safeDrawingPadding()) {
        val perPage = maxOf(1, ((maxHeight - Row72 * 2) / Row72).toInt())
        val pages = maxOf(1, (rows.size + perPage - 1) / perPage)
        var shown by remember(perPage) { mutableIntStateOf(0) }
        shown = shown.coerceIn(0, pages - 1)
        Column(Modifier.fillMaxSize()) {
            Row(Modifier.fillMaxWidth().height(Row72).ruleBelow(), verticalAlignment = Alignment.CenterVertically) {
                Text(
                    stringResource(R.string.layers),
                    Modifier.weight(1f).padding(horizontal = 24.dp),
                    color = Ink,
                    fontSize = 22.sp,
                    fontWeight = FontWeight.Medium,
                )
                PanelButton(stringResource(R.string.reset), {
                    canvas.resetLayers()
                    rows = canvas.layerRows()
                })
                PanelButton(stringResource(R.string.close), onClose)
            }
            Column(Modifier.weight(1f)) {
                for (row in rows.drop(shown * perPage).take(perPage)) {
                    Row(
                        Modifier.fillMaxWidth().height(Row72)
                            .clickable(enabled = row.layer >= 0 && !row.locked, interactionSource = null, indication = null) {
                                canvas.setLayer(row.layer, !row.visible)
                                rows = canvas.layerRows()
                            }
                            .padding(start = (24 + 24 * row.depth).dp, end = 24.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text(
                            if (row.layer < 0) row.name else layerName(row),
                            Modifier.weight(1f),
                            color = if (row.layer < 0 || row.locked) Grey else Ink,
                            fontSize = 19.sp,
                            fontWeight = if (row.layer < 0) FontWeight.Medium else FontWeight.Normal,
                            maxLines = 2,
                            overflow = TextOverflow.Ellipsis,
                        )
                        if (row.layer >= 0) {
                            Box(
                                Modifier.width(36.dp).height(36.dp).border(2.dp, if (row.locked) Grey else Ink)
                                    .padding(6.dp).background(if (row.visible) (if (row.locked) Grey else Ink) else Paper),
                            )
                        }
                    }
                }
            }
            Row(
                Modifier.fillMaxWidth().height(Row72).ruleAbove(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                PanelButton("‹", { if (shown > 0) shown-- }, enabled = shown > 0)
                Text(stringResource(R.string.page_of, shown + 1, pages), color = Ink, fontSize = 18.sp)
                PanelButton("›", { if (shown < pages - 1) shown++ }, enabled = shown < pages - 1)
            }
        }
    }
}

@Composable
private fun PanelButton(text: String, onClick: () -> Unit, enabled: Boolean = true) {
    Box(
        Modifier.width(112.dp).fillMaxHeight().clickable(enabled = enabled, interactionSource = null, indication = null, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, color = if (enabled) Ink else Color(0xFFA0A0A0), fontSize = 20.sp)
    }
}

private fun Modifier.ruleBelow() = drawBehind {
    drawLine(Ink, Offset(0f, size.height - 1f), Offset(size.width, size.height - 1f), 2f)
}

private fun Modifier.ruleAbove() = drawBehind { drawLine(Ink, Offset(0f, 1f), Offset(size.width, 1f), 2f) }
