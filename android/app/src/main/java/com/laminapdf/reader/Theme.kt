/*
 * SPDX-License-Identifier: MPL-2.0
 * Copyright SECURE CODE METADYNAMICS SL
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

package com.laminapdf.reader

import androidx.compose.foundation.border
import androidx.compose.material3.AlertDialogDefaults
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp

/** The colour around the pages, as 0xRRGGBB for the canvas. */
fun canvasBackground(dark: Boolean): Int = if (dark) 0x0C0F14 else 0xE7EAEF

private val Light = lightColorScheme(
    primary = Color(0xFF1D5BD6),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFFE6EEFC),
    onPrimaryContainer = Color(0xFF141922),
    background = Color(0xFFE7EAEF),
    onBackground = Color(0xFF141922),
    surface = Color(0xFFFFFFFF),
    onSurface = Color(0xFF141922),
    surfaceVariant = Color(0xFFF4F6F9),
    onSurfaceVariant = Color(0xFF5F6877),
    // Dialogs, menus and sheets: white like the bars (the library's default would tint them).
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFFFFFFF),
    surfaceContainer = Color(0xFFFFFFFF),
    surfaceContainerHigh = Color(0xFFFFFFFF),
    surfaceContainerHighest = Color(0xFFF4F6F9),
    secondaryContainer = Color(0xFFE6EEFC),
    onSecondaryContainer = Color(0xFF141922),
    outline = Color(0xFFD5DAE1),
    outlineVariant = Color(0xFFD5DAE1),
    error = Color(0xFFC3261F),
)

private val Dark = darkColorScheme(
    primary = Color(0xFF77A5FF),
    onPrimary = Color(0xFF0C1220),
    primaryContainer = Color(0xFF1B2A45),
    onPrimaryContainer = Color(0xFFE9EDF3),
    background = Color(0xFF0C0F14),
    onBackground = Color(0xFFE9EDF3),
    surface = Color(0xFF161A21),
    onSurface = Color(0xFFE9EDF3),
    surfaceVariant = Color(0xFF1D222B),
    onSurfaceVariant = Color(0xFF8E98A6),
    surfaceContainerLowest = Color(0xFF161A21),
    surfaceContainerLow = Color(0xFF161A21),
    surfaceContainer = Color(0xFF1D222B),
    surfaceContainerHigh = Color(0xFF1D222B),
    surfaceContainerHighest = Color(0xFF242A34),
    secondaryContainer = Color(0xFF1B2A45),
    onSecondaryContainer = Color(0xFFE9EDF3),
    outline = Color(0xFF2C333F),
    outlineVariant = Color(0xFF2C333F),
    error = Color(0xFFFF7B72),
)

// E-paper: black on white, the accent as ink (a colour panel shows blue as a dither, a greyscale one as grey).
private val Paper = Light.copy(
    primary = Color.Black,
    onPrimary = Color.White,
    primaryContainer = Color(0xFFE6E6E6),
    onPrimaryContainer = Color.Black,
    secondaryContainer = Color(0xFFE6E6E6),
    onSecondaryContainer = Color.Black,
    onSurface = Color.Black,
    onBackground = Color.Black,
    surfaceVariant = Color(0xFFE6E6E6),
    surfaceContainerHighest = Color(0xFFE6E6E6),
    onSurfaceVariant = Color(0xFF555555),
    outline = Color(0xFFA0A0A0),
    outlineVariant = Color(0xFFA0A0A0),
)

/** Whether the screen is e-paper, for what the colour scheme cannot say (borders in place of shadows). */
val LocalEpaper = staticCompositionLocalOf { false }

/** A dialog's edge: none where it has a shadow, a black line on e-paper, which has none. */
@Composable
fun Modifier.dialogEdge(): Modifier =
    if (LocalEpaper.current) border(2.dp, Color.Black, AlertDialogDefaults.shape) else this

/** The design tokens, light or dark. E-paper is always light, black on white. */
@Composable
fun ReaderTheme(dark: Boolean, epaper: Boolean = false, content: @Composable () -> Unit) {
    val scheme = if (epaper) Paper else if (dark) Dark else Light
    MaterialTheme(colorScheme = scheme) {
        // Text outside a Surface takes the theme's ink too.
        CompositionLocalProvider(LocalContentColor provides scheme.onSurface, LocalEpaper provides epaper, content = content)
    }
}
