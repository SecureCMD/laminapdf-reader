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
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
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
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// E-paper tokens: four greys, no shadows, no translucency, no motion; targets of at least 64 dp.
private val Ink = Color(0xFF000000)
private val Grey = Color(0xFF555555)
private val Light = Color(0xFFA0A0A0)
private val Faint = Color(0xFFE6E6E6)
private val Paper = Color(0xFFFFFFFF)
private val Rule = 2.dp
private val Target = 72.dp

/** A plain clickable with no ripple or other animation. */
private fun Modifier.press(onClick: () -> Unit) = clickable(interactionSource = null, indication = null, onClick = onClick)

private fun Modifier.ruleBelow() = drawBehind {
    drawLine(Ink, Offset(0f, size.height - Rule.toPx() / 2), Offset(size.width, size.height - Rule.toPx() / 2), Rule.toPx())
}

private fun Modifier.ruleAbove() = drawBehind {
    drawLine(Ink, Offset(0f, Rule.toPx() / 2), Offset(size.width, Rule.toPx() / 2), Rule.toPx())
}

/** Page number at the bottom right: no pill, no fade. */
@Composable
fun EpaperPageNumber(page: Int, count: Int, modifier: Modifier = Modifier) {
    Text(
        stringResource(R.string.page_of, page + 1, count),
        modifier.safeDrawingPadding().padding(horizontal = 20.dp, vertical = 12.dp),
        color = Grey,
        fontSize = 18.sp,
    )
}

/**
 * The reading menu: a top bar and a bottom panel shown together in one refresh. A tap on the page between
 * them closes it.
 */
@Composable
fun EpaperMenu(
    title: String,
    page: Int,
    count: Int,
    darkness: Int,
    onClose: () -> Unit,
    onLibrary: () -> Unit,
    onGoToPage: (Int) -> Unit,
    onFit: () -> Unit,
    onDarkness: () -> Unit,
    onRefresh: () -> Unit,
    onSettings: () -> Unit,
    onContents: (() -> Unit)? = null,
    onSearch: (() -> Unit)? = null,
    onLayers: (() -> Unit)? = null,
    onComments: (() -> Unit)? = null,
    onPen: (() -> Unit)? = null,
) {
    Box(Modifier.fillMaxSize().pointerInput(Unit) { detectTapGestures { onClose() } }) {
        Row(
            Modifier.align(Alignment.TopCenter).fillMaxWidth().background(Paper).safeDrawingPadding()
                .height(Target).ruleBelow(),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            MenuButton("‹ " + stringResource(R.string.library), onLibrary)
            Text(
                title,
                Modifier.weight(1f).padding(horizontal = 12.dp),
                color = Ink,
                fontSize = 20.sp,
                fontWeight = FontWeight.Medium,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
        Column(Modifier.align(Alignment.BottomCenter).fillMaxWidth().background(Paper).ruleAbove().safeDrawingPadding()) {
            PageSlider(page, count, onGoToPage)
            val buttons = buildList {
                if (onContents != null) add(stringResource(R.string.contents) to onContents)
                if (onSearch != null) add(stringResource(R.string.search) to onSearch)
                if (onComments != null) add(stringResource(R.string.comments) to onComments)
                if (onLayers != null) add(stringResource(R.string.layers) to onLayers)
                if (onPen != null) add(stringResource(R.string.pen) to onPen)
                add(stringResource(R.string.fit) to onFit)
                add(stringResource(R.string.darkness, darkness) to onDarkness)
                add(stringResource(R.string.refresh) to onRefresh)
                add(stringResource(R.string.settings) to onSettings)
            }
            // More than six do not fit one row with readable labels: the document's tools go on a row above.
            val rows = if (buttons.size > 6) listOf(buttons.dropLast(4), buttons.takeLast(4)) else listOf(buttons)
            for (row in rows) {
                Row(Modifier.fillMaxWidth().height(Target), horizontalArrangement = Arrangement.SpaceEvenly) {
                    for ((label, action) in row) MenuButton(label, action, Modifier.weight(1f))
                }
            }
        }
    }
}

@Composable
private fun MenuButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier) {
    Box(modifier.fillMaxHeight().heightIn(min = Target).press(onClick).padding(horizontal = 16.dp), contentAlignment = Alignment.Center) {
        Text(text, color = Ink, fontSize = 18.sp, maxLines = 1)
    }
}

/** Dragging shows the target page number only; the page renders on release (no live preview). */
@Composable
private fun PageSlider(page: Int, count: Int, onGoToPage: (Int) -> Unit) {
    var target by remember { mutableIntStateOf(-1) }
    var width by remember { mutableStateOf(1f) }
    val shown = if (target >= 0) target else page
    fun pageAt(x: Float) = ((x / width).coerceIn(0f, 1f) * (count - 1) + 0.5f).toInt().coerceIn(0, maxOf(0, count - 1))
    Row(Modifier.fillMaxWidth().height(Target).padding(horizontal = 20.dp), verticalAlignment = Alignment.CenterVertically) {
        Box(
            Modifier.weight(1f).fillMaxHeight()
                .pointerInput(count) {
                    width = size.width.toFloat()
                    detectTapGestures { onGoToPage(pageAt(it.x)) }
                }
                .pointerInput(count) {
                    width = size.width.toFloat()
                    detectHorizontalDragGestures(
                        onDragStart = { target = pageAt(it.x) },
                        onDragEnd = { if (target >= 0) onGoToPage(target); target = -1 },
                        onDragCancel = { target = -1 },
                    ) { change, _ -> target = pageAt(change.position.x) }
                }
                .drawBehind {
                    val y = size.height / 2
                    drawLine(Light, Offset(0f, y), Offset(size.width, y), Rule.toPx())
                    val f = if (count > 1) shown.toFloat() / (count - 1) else 0f
                    drawLine(Ink, Offset(0f, y), Offset(size.width * f, y), Rule.toPx() * 2)
                    drawCircle(Ink, 10.dp.toPx(), Offset(size.width * f, y))
                },
        )
        Spacer(Modifier.width(16.dp))
        Text(stringResource(R.string.page_of, shown + 1, count), color = Ink, fontSize = 18.sp)
    }
}

/** E-paper settings of this device. */
@Composable
fun EpaperSettings(settings: ReaderSettings, onClose: () -> Unit) {
    Column(Modifier.fillMaxSize().background(Paper).safeDrawingPadding()) {
        Row(Modifier.fillMaxWidth().height(Target).ruleBelow(), verticalAlignment = Alignment.CenterVertically) {
            MenuButton("‹ " + stringResource(R.string.back), onClose)
            Text(stringResource(R.string.epaper), color = Ink, fontSize = 22.sp, fontWeight = FontWeight.Medium)
        }
        Column(Modifier.verticalScroll(rememberScrollState()).padding(20.dp)) {
            Setting(
                stringResource(R.string.epaper_mode),
                stringResource(if (Epaper.detected) R.string.epaper_detected else R.string.epaper_not_detected),
            ) {
                Choices(
                    listOf(stringResource(R.string.mode_auto), stringResource(R.string.on), stringResource(R.string.off)),
                    listOf(ReaderSettings.MODE_AUTO, ReaderSettings.MODE_ON, ReaderSettings.MODE_OFF),
                    settings.epaperMode,
                ) { settings.epaperMode = it }
            }
            Setting(stringResource(R.string.full_refresh), stringResource(R.string.full_refresh_hint)) {
                Choices(listOf("4", "8", "16", stringResource(R.string.never)), listOf(4, 8, 16, 0), settings.fullRefreshEvery) {
                    settings.fullRefreshEvery = it
                }
            }
            Setting(stringResource(R.string.turn_with), stringResource(R.string.turn_with_hint)) {
                Choices(
                    listOf(stringResource(R.string.taps), stringResource(R.string.keys), stringResource(R.string.both)),
                    listOf(ReaderSettings.TURN_TAPS, ReaderSettings.TURN_KEYS, ReaderSettings.TURN_BOTH),
                    settings.turnWith,
                ) { settings.turnWith = it }
            }
            Setting(stringResource(R.string.text_darkness), stringResource(R.string.text_darkness_hint)) {
                Choices(listOf("0", "1", "2", "3"), listOf(0, 1, 2, 3), settings.textDarkness) { settings.textDarkness = it }
            }
            Setting(
                stringResource(R.string.color_panel),
                stringResource(if (Epaper.colorDetected) R.string.color_panel_detected else R.string.color_panel_hint),
            ) {
                Choices(
                    listOf(stringResource(R.string.mode_auto), stringResource(R.string.on), stringResource(R.string.off)),
                    listOf(ReaderSettings.MODE_AUTO, ReaderSettings.MODE_ON, ReaderSettings.MODE_OFF),
                    settings.colorPanelMode,
                ) { settings.colorPanelMode = it }
            }
            Setting(stringResource(R.string.pages), null) {
                Choices(
                    listOf(stringResource(R.string.one_at_a_time), stringResource(R.string.continuous)),
                    listOf(1, 0),
                    if (settings.paged) 1 else 0,
                ) { settings.paged = it == 1 }
            }
            Setting(stringResource(R.string.two_pages), null) {
                Choices(
                    listOf(stringResource(R.string.off), stringResource(R.string.on), stringResource(R.string.cover_alone)),
                    listOf(ReaderSettings.SPREADS_NONE, ReaderSettings.SPREADS_PAIRS, ReaderSettings.SPREADS_COVER),
                    settings.spreads,
                ) { settings.spreads = it }
            }
            Setting(stringResource(R.string.direction), null) {
                Choices(
                    listOf(stringResource(R.string.left_to_right), stringResource(R.string.right_to_left)),
                    listOf(0, 1),
                    if (settings.rightToLeft) 1 else 0,
                ) { settings.rightToLeft = it == 1 }
            }
            Setting(stringResource(R.string.show_page_number), null) {
                Choices(
                    listOf(stringResource(R.string.on), stringResource(R.string.off)),
                    listOf(1, 0),
                    if (settings.showPageNumber) 1 else 0,
                ) { settings.showPageNumber = it == 1 }
            }
            if (Epaper.panel == null) {
                Text(stringResource(R.string.refresh_mode_hint), Modifier.padding(vertical = 12.dp), color = Grey, fontSize = 16.sp)
            }
        }
    }
}

@Composable
private fun Setting(title: String, hint: String?, content: @Composable () -> Unit) {
    Column(Modifier.fillMaxWidth().padding(vertical = 12.dp)) {
        Text(title, color = Ink, fontSize = 20.sp, fontWeight = FontWeight.Medium)
        if (hint != null) Text(hint, color = Grey, fontSize = 16.sp)
        Spacer(Modifier.height(10.dp))
        content()
        Spacer(Modifier.height(12.dp))
        Box(Modifier.fillMaxWidth().height(1.dp).background(Faint))
    }
}

/** A segmented choice: the selected segment is solid black. */
@Composable
private fun Choices(labels: List<String>, values: List<Int>, selected: Int, onSelect: (Int) -> Unit) {
    Row(Modifier.fillMaxWidth().height(64.dp).border(Rule, Ink)) {
        labels.forEachIndexed { i, label ->
            val on = values[i] == selected
            Box(
                Modifier.weight(1f).fillMaxHeight().background(if (on) Ink else Paper).press { onSelect(values[i]) },
                contentAlignment = Alignment.Center,
            ) {
                Text(label, color = if (on) Paper else Ink, fontSize = 18.sp, maxLines = 1)
            }
            if (i < labels.size - 1) Box(Modifier.width(Rule).fillMaxHeight().background(Ink))
        }
    }
}
