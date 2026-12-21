// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay
import kotlin.math.roundToInt

/**
 * Floating reading bar of the LCD viewer: page slider, zoom out/in, fit, the current zoom, night mode and
 * the dimming slider. It shows with the reading menu (centre tap) and moves out of the way while reading.
 * The bookmark control joins this row in its issue.
 */
@Composable
fun ReaderBar(
    canvas: NativeCanvas,
    page: Int,
    pageCount: Int,
    onGoToPage: (Int) -> Unit,
    onPage: (Int) -> Unit,
    bookmarked: Boolean,
    onBookmarkToggle: () -> Unit,
    nightMode: Boolean,
    onNightToggle: () -> Unit,
    brightness: Int,
    onBrightness: (Int) -> Unit,
    modifier: Modifier = Modifier,
) {
    // While the bar is shown, follow the canvas: zoom in device pixels per point (stats[13]) and the page
    // read (a fling moves it without a page event, so it is polled like the zoom).
    var zoom by remember { mutableStateOf(1f) }
    var shownPage by remember { mutableIntStateOf(page) }
    LaunchedEffect(canvas) {
        val s = FloatArray(NativeCanvas.STATS_SIZE)
        while (true) {
            canvas.stats(s)
            zoom = s[13]
            val p = canvas.currentPage
            if (p != shownPage) {
                shownPage = p
                onPage(p)
            }
            delay(200)
        }
    }
    val colors = MaterialTheme.colorScheme
    Box(modifier.safeDrawingPadding().padding(horizontal = 24.dp, vertical = 16.dp), contentAlignment = Alignment.Center) {
        Row(
            Modifier.shadow(6.dp, RoundedCornerShape(32.dp))
                .background(colors.surface, RoundedCornerShape(32.dp))
                .padding(horizontal = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            TextButton(onClick = { canvas.zoomBy(0.8f) }) { Text("−", fontSize = 22.sp) }
            Text(
                "${(zoom * 100f).roundToInt()}%",
                Modifier.widthIn(min = 56.dp),
                color = colors.onSurface,
                fontSize = 15.sp,
                textAlign = TextAlign.Center,
            )
            TextButton(onClick = { canvas.zoomBy(1.25f) }) { Text("+", fontSize = 22.sp) }
            TextButton(onClick = { canvas.fit() }) { Text(stringResource(R.string.fit), fontSize = 16.sp) }
            PageSlider(
                page = shownPage,
                count = pageCount,
                onGoToPage = onGoToPage,
                modifier = Modifier.weight(1f).height(56.dp),
                ink = colors.onSurface,
                track = colors.outlineVariant,
            )
            TextButton(onClick = onBookmarkToggle) {
                Text(
                    stringResource(if (bookmarked) R.string.bookmarked else R.string.bookmark),
                    color = if (bookmarked) colors.primary else colors.onSurface,
                    fontSize = 16.sp,
                    fontWeight = if (bookmarked) FontWeight.Bold else FontWeight.Normal,
                )
            }
            TextButton(onClick = onNightToggle) {
                Text(
                    stringResource(R.string.night),
                    color = if (nightMode) colors.primary else colors.onSurface,
                    fontSize = 16.sp,
                    fontWeight = if (nightMode) FontWeight.Bold else FontWeight.Normal,
                )
            }
            // Dims the page with a scrim over the canvas (0..80 %), not the screen's brightness.
            Slider(
                value = brightness / 100f,
                onValueChange = { onBrightness((it * 100f).roundToInt().coerceIn(0, 80)) },
                valueRange = 0f..0.8f,
                modifier = Modifier.width(140.dp).padding(end = 8.dp),
            )
        }
    }
}
