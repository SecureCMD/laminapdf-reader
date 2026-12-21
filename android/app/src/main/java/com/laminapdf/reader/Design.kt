// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color

/** The reader's colours in light and dark, derived from the tokens the UI already used. */
private val LightColors = lightColorScheme(
    primary = Color(0xFF1D5BD6),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFFE6EEFC),
    onPrimaryContainer = Color(0xFF1B1F24),
    secondaryContainer = Color(0xFFE6EEFC),
    onSecondaryContainer = Color(0xFF1B1F24),
    background = Color(0xFFE8E8EC),
    onBackground = Color(0xFF1B1F24),
    surface = Color(0xFFFFFFFF),
    onSurface = Color(0xFF1B1F24),
    surfaceVariant = Color(0xFFE8E8EC),
    onSurfaceVariant = Color(0xFF5B6470),
    outlineVariant = Color(0xFFD0D3D8),
)

private val DarkColors = darkColorScheme(
    primary = Color(0xFF9DBBFF),
    onPrimary = Color(0xFF0A1F44),
    primaryContainer = Color(0xFF1D3D7A),
    onPrimaryContainer = Color(0xFFD8E2FF),
    secondaryContainer = Color(0xFF2A3342),
    onSecondaryContainer = Color(0xFFD8E2FF),
    background = Color(0xFF101418),
    onBackground = Color(0xFFE3E6EA),
    surface = Color(0xFF161A20),
    onSurface = Color(0xFFE3E6EA),
    surfaceVariant = Color(0xFF20262E),
    onSurfaceVariant = Color(0xFFA9B1BC),
    outlineVariant = Color(0xFF3A424D),
)

/** The app theme: it follows the system's light or dark mode. */
@Composable
fun ReaderTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = if (isSystemInDarkTheme()) DarkColors else LightColors) {
        Surface(Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background) { content() }
    }
}
