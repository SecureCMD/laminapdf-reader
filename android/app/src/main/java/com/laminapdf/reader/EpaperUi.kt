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
internal val Ink = Color(0xFF000000)
internal val Grey = Color(0xFF555555)
private val Light = Color(0xFFA0A0A0)
internal val Faint = Color(0xFFE6E6E6)
internal val Paper = Color(0xFFFFFFFF)
internal val Rule = 2.dp
internal val Target = 72.dp

/** A plain clickable with no ripple or other animation. */
internal fun Modifier.press(onClick: () -> Unit) = clickable(interactionSource = null, indication = null, onClick = onClick)

internal fun Modifier.ruleBelow(color: Color = Ink) = drawBehind {
    drawLine(color, Offset(0f, size.height - Rule.toPx() / 2), Offset(size.width, size.height - Rule.toPx() / 2), Rule.toPx())
}

internal fun Modifier.ruleAbove() = drawBehind {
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
            Row(Modifier.fillMaxWidth().height(Target), horizontalArrangement = Arrangement.SpaceEvenly) {
                if (onContents != null) MenuButton(stringResource(R.string.contents), onContents, Modifier.weight(1f))
                if (onSearch != null) MenuButton(stringResource(R.string.search), onSearch, Modifier.weight(1f))
                MenuButton(stringResource(R.string.fit), onFit, Modifier.weight(1f))
                MenuButton(stringResource(R.string.darkness, darkness), onDarkness, Modifier.weight(1f))
                MenuButton(stringResource(R.string.refresh), onRefresh, Modifier.weight(1f))
                MenuButton(stringResource(R.string.settings), onSettings, Modifier.weight(1f))
            }
        }
    }
}

@Composable
internal fun MenuButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier, color: Color = Ink) {
    Box(modifier.fillMaxHeight().heightIn(min = Target).press(onClick).padding(horizontal = 16.dp), contentAlignment = Alignment.Center) {
        Text(text, color = color, fontSize = 18.sp, maxLines = 1)
    }
}

/** Dragging shows the target page number only; the page renders on release (no live preview). */
@Composable
internal fun PageSlider(
    page: Int,
    count: Int,
    onGoToPage: (Int) -> Unit,
    modifier: Modifier = Modifier,
    ink: Color = Ink,
    track: Color = Light,
) {
    var target by remember { mutableIntStateOf(-1) }
    var width by remember { mutableStateOf(1f) }
    val shown = if (target >= 0) target else page
    fun pageAt(x: Float) = ((x / width).coerceIn(0f, 1f) * (count - 1) + 0.5f).toInt().coerceIn(0, maxOf(0, count - 1))
    Row(modifier.fillMaxWidth().height(Target).padding(horizontal = 20.dp), verticalAlignment = Alignment.CenterVertically) {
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
                    drawLine(track, Offset(0f, y), Offset(size.width, y), Rule.toPx())
                    val f = if (count > 1) shown.toFloat() / (count - 1) else 0f
                    drawLine(ink, Offset(0f, y), Offset(size.width * f, y), Rule.toPx() * 2)
                    drawCircle(ink, 10.dp.toPx(), Offset(size.width * f, y))
                },
        )
        Spacer(Modifier.width(16.dp))
        Text(stringResource(R.string.page_of, shown + 1, count), color = ink, fontSize = 18.sp)
    }
}

@Composable
internal fun Setting(
    title: String,
    hint: String?,
    content: @Composable () -> Unit,
    titleColor: Color = Ink,
    hintColor: Color = Grey,
    ruleColor: Color = Faint,
) {
    Column(Modifier.fillMaxWidth().padding(vertical = 12.dp)) {
        Text(title, color = titleColor, fontSize = 20.sp, fontWeight = FontWeight.Medium)
        if (hint != null) Text(hint, color = hintColor, fontSize = 16.sp)
        Spacer(Modifier.height(10.dp))
        content()
        Spacer(Modifier.height(12.dp))
        Box(Modifier.fillMaxWidth().height(1.dp).background(ruleColor))
    }
}

/** A segmented choice: the selected segment is solid ink. */
@Composable
internal fun Choices(
    labels: List<String>,
    values: List<Int>,
    selected: Int,
    onSelect: (Int) -> Unit,
    ink: Color = Ink,
    paper: Color = Paper,
) {
    Row(Modifier.fillMaxWidth().height(64.dp).border(Rule, ink)) {
        labels.forEachIndexed { i, label ->
            val on = values[i] == selected
            Box(
                Modifier.weight(1f).fillMaxHeight().background(if (on) ink else paper).press { onSelect(values[i]) },
                contentAlignment = Alignment.Center,
            ) {
                Text(label, color = if (on) paper else ink, fontSize = 18.sp, maxLines = 1)
            }
            if (i < labels.size - 1) Box(Modifier.width(Rule).fillMaxHeight().background(ink))
        }
    }
}
