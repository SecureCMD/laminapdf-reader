// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/**
 * General device settings: reading, e-paper and (debug builds) the diagnostics overlay. E-paper opens it
 * with its fixed paper and ink colours; elsewhere it follows the app theme.
 */
@Composable
fun SettingsScreen(settings: ReaderSettings, onClose: () -> Unit, epaper: Boolean = false) {
    val cs = MaterialTheme.colorScheme
    val bg = if (epaper) Paper else cs.background
    val fg: Color = if (epaper) Ink else cs.onSurface
    val soft: Color = if (epaper) Grey else cs.onSurfaceVariant
    val rule: Color = if (epaper) Faint else cs.outlineVariant
    val button: @Composable (String, String?, @Composable () -> Unit) -> Unit = { title, hint, body ->
        Setting(title, hint, body, titleColor = fg, hintColor = soft, ruleColor = rule)
    }
    val choices: @Composable (List<String>, List<Int>, Int, (Int) -> Unit) -> Unit = { labels, values, selected, onSelect ->
        Choices(labels, values, selected, onSelect, ink = fg, paper = bg)
    }
    Column(Modifier.fillMaxSize().background(bg).safeDrawingPadding()) {
        Row(Modifier.fillMaxWidth().height(Target).ruleBelow(fg), verticalAlignment = Alignment.CenterVertically) {
            MenuButton("‹ " + stringResource(R.string.back), onClose, color = fg)
            Text(stringResource(R.string.settings), color = fg, fontSize = 22.sp, fontWeight = FontWeight.Medium)
        }
        Column(Modifier.verticalScroll(rememberScrollState()).padding(20.dp)) {
            SectionTitle(stringResource(R.string.reading), fg)
            button(stringResource(R.string.pages), null) {
                choices(
                    listOf(stringResource(R.string.one_at_a_time), stringResource(R.string.continuous)),
                    listOf(1, 0),
                    if (settings.paged) 1 else 0,
                ) { settings.paged = it == 1 }
            }
            if (settings.paged) {
                button(stringResource(R.string.double_page), null) {
                    choices(
                        listOf(stringResource(R.string.on), stringResource(R.string.off)),
                        listOf(1, 0),
                        if (settings.spread) 1 else 0,
                    ) { settings.spread = it == 1 }
                }
            }
            button(stringResource(R.string.night), null) {
                choices(
                    listOf(stringResource(R.string.on), stringResource(R.string.off)),
                    listOf(1, 0),
                    if (settings.nightMode) 1 else 0,
                ) { settings.nightMode = it == 1 }
            }
            button(stringResource(R.string.turn_with), stringResource(R.string.turn_with_hint)) {
                choices(
                    listOf(stringResource(R.string.taps), stringResource(R.string.keys), stringResource(R.string.both)),
                    listOf(ReaderSettings.TURN_TAPS, ReaderSettings.TURN_KEYS, ReaderSettings.TURN_BOTH),
                    settings.turnWith,
                ) { settings.turnWith = it }
            }
            button(
                stringResource(R.string.epaper_mode),
                stringResource(if (Epaper.detected) R.string.epaper_detected else R.string.epaper_not_detected),
            ) {
                choices(
                    listOf(stringResource(R.string.mode_auto), stringResource(R.string.on), stringResource(R.string.off)),
                    listOf(ReaderSettings.MODE_AUTO, ReaderSettings.MODE_ON, ReaderSettings.MODE_OFF),
                    settings.epaperMode,
                ) { settings.epaperMode = it }
            }
            SectionTitle(stringResource(R.string.epaper), fg)
            button(stringResource(R.string.full_refresh), stringResource(R.string.full_refresh_hint)) {
                choices(listOf("4", "8", "16", stringResource(R.string.never)), listOf(4, 8, 16, 0), settings.fullRefreshEvery) {
                    settings.fullRefreshEvery = it
                }
            }
            button(stringResource(R.string.text_darkness), stringResource(R.string.text_darkness_hint)) {
                choices(listOf("0", "1", "2", "3"), listOf(0, 1, 2, 3), settings.textDarkness) { settings.textDarkness = it }
            }
            button(stringResource(R.string.show_page_number), null) {
                choices(
                    listOf(stringResource(R.string.on), stringResource(R.string.off)),
                    listOf(1, 0),
                    if (settings.showPageNumber) 1 else 0,
                ) { settings.showPageNumber = it == 1 }
            }
            if (Epaper.panel == null) {
                Text(stringResource(R.string.refresh_mode_hint), Modifier.padding(vertical = 12.dp), color = soft, fontSize = 16.sp)
            }
            if (BuildConfig.DEBUG) {
                SectionTitle(stringResource(R.string.diagnostics), fg)
                button(stringResource(R.string.overlay), stringResource(R.string.overlay_hint)) {
                    choices(
                        listOf(stringResource(R.string.on), stringResource(R.string.off)),
                        listOf(1, 0),
                        if (settings.debugOverlay) 1 else 0,
                    ) { settings.debugOverlay = it == 1 }
                }
            }
        }
    }
}

@Composable
private fun SectionTitle(text: String, color: Color) {
    Text(
        text,
        Modifier.fillMaxWidth().padding(top = 12.dp, bottom = 4.dp),
        color = color,
        fontSize = 18.sp,
        fontWeight = FontWeight.Bold,
    )
}
