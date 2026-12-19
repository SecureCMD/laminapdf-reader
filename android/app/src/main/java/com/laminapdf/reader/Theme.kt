/*
 * SPDX-License-Identifier: MPL-2.0
 * Copyright SECURE CODE METADYNAMICS SL
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

package com.laminapdf.reader

import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.graphics.Color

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
    surfaceContainer = Color(0xFF1D222B),
    surfaceContainerHigh = Color(0xFF1D222B),
    outline = Color(0xFF2C333F),
    outlineVariant = Color(0xFF2C333F),
    error = Color(0xFFFF7B72),
)

/** The design tokens, light or dark. E-paper is always light. */
@Composable
fun ReaderTheme(dark: Boolean, content: @Composable () -> Unit) {
    val scheme = if (dark) Dark else Light
    MaterialTheme(colorScheme = scheme) {
        // Text outside a Surface takes the theme's ink too.
        CompositionLocalProvider(LocalContentColor provides scheme.onSurface, content = content)
    }
}
