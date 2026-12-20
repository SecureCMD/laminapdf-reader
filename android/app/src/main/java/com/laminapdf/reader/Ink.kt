// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/** The pen: which tool, its colour and width, and the document's edit state, for the ink bar. */
class InkController(private val canvas: NativeCanvas, private val settings: ReaderSettings) {
    /** The ink bar is open: the stylus draws. */
    var active by mutableStateOf(false)
        private set
    var tool by mutableIntStateOf(NativeCanvas.TOOL_PEN)
        private set

    /** NativeCanvas.EDIT_* bits. */
    var state by mutableIntStateOf(0)
        private set

    /** The last edit or save could not be made: R.string id of the message, or 0. */
    var problem by mutableIntStateOf(0)

    val penColor: Int get() = settings.penColor
    val highlighterColor: Int get() = settings.highlighterColor
    val color: Int get() = if (tool == NativeCanvas.TOOL_HIGHLIGHTER) settings.highlighterColor else settings.penColor
    val width: Int get() = if (tool == NativeCanvas.TOOL_HIGHLIGHTER) settings.highlighterWidth else settings.penWidth

    fun open() {
        active = true
        apply()
    }

    fun close() {
        active = false
        canvas.setTool(NativeCanvas.TOOL_NONE, 0, 0f, 0f)
    }

    fun choose(t: Int) {
        tool = t
        apply()
    }

    fun chooseColor(rgb: Int) {
        if (tool == NativeCanvas.TOOL_HIGHLIGHTER) settings.highlighterColor = rgb else settings.penColor = rgb
        apply()
    }

    fun chooseWidth(index: Int) {
        if (tool == NativeCanvas.TOOL_HIGHLIGHTER) settings.highlighterWidth = index else settings.penWidth = index
        apply()
    }

    fun undo() = canvas.undo()
    fun redo() = canvas.redo()

    /** The canvas reported an edit (UI thread). */
    fun edited(error: Int) {
        state = canvas.editState
        if (error == NativeCanvas.EDIT_ERROR_READ_ONLY) problem = R.string.ink_read_only
        else if (error != 0) problem = R.string.ink_failed
    }

    val dirty: Boolean get() = canvas.editState and NativeCanvas.EDIT_DIRTY != 0

    private fun apply() {
        if (!active) return
        when (tool) {
            NativeCanvas.TOOL_HIGHLIGHTER ->
                canvas.setTool(tool, settings.highlighterColor, HIGHLIGHTER_WIDTHS[settings.highlighterWidth.coerceIn(0, 2)], 0.35f)
            NativeCanvas.TOOL_ERASER -> canvas.setTool(tool, 0, 0f, 0f)
            else -> canvas.setTool(tool, settings.penColor, PEN_WIDTHS[settings.penWidth.coerceIn(0, 2)], 1f)
        }
    }

    companion object {
        val PEN_COLORS = intArrayOf(0x000000, 0x1D4ED8, 0xDC2626, 0x15803D)
        val HIGHLIGHTER_COLORS = intArrayOf(0xFFD400, 0x7CE08A, 0xFF8AC8, 0x7CC4FF)
        val PEN_WIDTHS = floatArrayOf(0.8f, 1.5f, 3f)
        val HIGHLIGHTER_WIDTHS = floatArrayOf(8f, 12f, 18f)
    }
}

/** Wires the canvas's edit events to the controller. */
@Composable
fun InkEffects(ink: InkController, canvas: NativeCanvas) {
    DisposableEffect(canvas) {
        canvas.onEdit = { ink.edited(it) }
        onDispose { canvas.onEdit = null }
    }
}

/** The bar under the top bar while the pen is out: tools, colour, width, undo and redo, done. */
@Composable
fun InkBar(ink: InkController, settings: ReaderSettings, epaper: Boolean, onDone: () -> Unit) {
    // E-paper: black on white, no accent colour.
    val base = MaterialTheme.colorScheme
    val themed = if (epaper) base.copy(primary = Color.Black, onPrimary = Color.White, surface = Color.White) else base
    MaterialTheme(colorScheme = themed) { InkBarContent(ink, settings, epaper, onDone) }
}

@Composable
private fun InkBarContent(ink: InkController, settings: ReaderSettings, epaper: Boolean, onDone: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val on = if (epaper) Color.Black else scheme.primary
    Row(
        Modifier.fillMaxWidth().background(scheme.surface).horizontalScroll(rememberScrollState())
            .padding(horizontal = 8.dp).height(56.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        @Composable
        fun toolButton(label: Int, t: Int) {
            val chosen = ink.tool == t
            Text(
                stringResource(label),
                Modifier.clip(RoundedCornerShape(8.dp))
                    .background(if (chosen) on else Color.Transparent)
                    .clickable { ink.choose(t) }
                    .semantics { selected = chosen }
                    .padding(horizontal = 12.dp, vertical = 8.dp),
                color = if (chosen) (if (epaper) Color.White else scheme.onPrimary) else scheme.onSurface,
                fontSize = 16.sp,
            )
        }
        toolButton(R.string.pen, NativeCanvas.TOOL_PEN)
        toolButton(R.string.highlighter, NativeCanvas.TOOL_HIGHLIGHTER)
        toolButton(R.string.eraser, NativeCanvas.TOOL_ERASER)
        if (ink.tool != NativeCanvas.TOOL_ERASER) {
            Spacer(Modifier.width(8.dp))
            val colors = if (ink.tool == NativeCanvas.TOOL_HIGHLIGHTER) InkController.HIGHLIGHTER_COLORS else InkController.PEN_COLORS
            val names = if (ink.tool == NativeCanvas.TOOL_HIGHLIGHTER) {
                intArrayOf(R.string.yellow, R.string.green, R.string.pink, R.string.blue)
            } else {
                intArrayOf(R.string.black, R.string.blue, R.string.red, R.string.green)
            }
            colors.forEachIndexed { i, rgb ->
                val chosen = ink.color == rgb
                val label = stringResource(names[i])
                Box(
                    Modifier.size(40.dp).clip(CircleShape).clickable { ink.chooseColor(rgb) }
                        .semantics { contentDescription = label; selected = chosen },
                    contentAlignment = Alignment.Center,
                ) {
                    Box(
                        Modifier.size(if (chosen) 30.dp else 24.dp).clip(CircleShape).background(Color(0xFF000000.toInt() or rgb))
                            .border(if (chosen) 3.dp else 1.dp, if (chosen) on else scheme.outline, CircleShape),
                    )
                }
            }
            Spacer(Modifier.width(8.dp))
            val widths = intArrayOf(R.string.thin, R.string.medium, R.string.thick)
            for (i in 0..2) {
                val chosen = ink.width == i
                val label = stringResource(widths[i])
                Box(
                    Modifier.size(40.dp).clip(CircleShape).clickable { ink.chooseWidth(i) }
                        .semantics { contentDescription = label; selected = chosen },
                    contentAlignment = Alignment.Center,
                ) {
                    Box(Modifier.size((6 + 5 * i).dp).clip(CircleShape).background(if (chosen) on else scheme.onSurfaceVariant))
                }
            }
        }
        Spacer(Modifier.width(8.dp))
        TextButton(onClick = ink::undo, enabled = ink.state and NativeCanvas.EDIT_CAN_UNDO != 0) {
            Text(stringResource(R.string.undo), fontSize = 16.sp)
        }
        TextButton(onClick = ink::redo, enabled = ink.state and NativeCanvas.EDIT_CAN_REDO != 0) {
            Text(stringResource(R.string.redo), fontSize = 16.sp)
        }
        TextButton(onClick = { settings.fingerDraws = !settings.fingerDraws }) {
            Text((if (settings.fingerDraws) "✓ " else "") + stringResource(R.string.draw_with_finger), fontSize = 16.sp)
        }
        TextButton(onClick = onDone) { Text(stringResource(R.string.done), fontSize = 16.sp) }
    }
}
