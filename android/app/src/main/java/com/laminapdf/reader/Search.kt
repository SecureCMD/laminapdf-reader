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
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay

/** Search in the open document: the query, its options (remembered) and the matches as the canvas finds them. */
class SearchController(private val canvas: NativeCanvas, private val settings: ReaderSettings) {
    var open by mutableStateOf(false)
    var query by mutableStateOf("")
    var state by mutableStateOf(SearchState(false, false, 0, 0, -1))
        private set
    val matches = mutableStateListOf<SearchMatch>()

    /** Bumped on every new search: the polling loop restarts with it. */
    var generation by mutableIntStateOf(0)
        private set

    fun run() {
        matches.clear()
        val q = query.trim()
        if (q.isEmpty()) canvas.clearSearch() else canvas.search(q, settings.searchMatchCase, settings.searchWholeWords, settings.searchIgnoreAccents)
        state = canvas.searchState()
        generation++
    }

    fun close() {
        open = false
        query = ""
        canvas.clearSearch()
        matches.clear()
        state = canvas.searchState()
        generation++
    }

    fun step(direction: Int) {
        canvas.stepMatch(direction)
        state = canvas.searchState()
    }

    fun show(m: SearchMatch) {
        canvas.showMatch(m.index)
        state = canvas.searchState()
    }

    /** Takes the new matches; false once the search is over. */
    fun poll(): Boolean {
        val s = canvas.searchState()
        if (s.count > matches.size) {
            val first = matches.isEmpty()
            for (i in matches.size until s.count) canvas.searchMatch(i)?.let { matches.add(it) }
            // The first match found is shown at once: the nearest from the page being read.
            if (first && s.current < 0) canvas.stepMatch(1)
        }
        state = canvas.searchState()
        return state.active && !state.done
    }

    fun countLabel(noMatches: String): String {
        if (!state.active) return ""
        if (state.count == 0) return if (state.done) noMatches else "…"
        val n = if (state.current >= 0) "${state.current + 1} / ${state.count}" else "${state.count}"
        return if (state.done) n else "$n+"
    }
}

/** Polls the search while it runs and starts it again a moment after typing stops. */
@Composable
fun SearchEffects(search: SearchController) {
    LaunchedEffect(search.query) {
        if (!search.open) return@LaunchedEffect
        delay(250)
        search.run()
    }
    LaunchedEffect(search.generation) {
        while (search.poll()) delay(150)
    }
}

/** The search field with its count, previous and next, and the option chips. */
@Composable
fun SearchBar(search: SearchController, settings: ReaderSettings, epaper: Boolean) {
    // E-paper: greyscale tokens, so the accent becomes ink.
    val base = MaterialTheme.colorScheme
    val scheme = if (epaper) base.copy(primary = base.onSurface, onPrimary = base.surface) else base
    MaterialTheme(colorScheme = scheme) { SearchBarContent(search, settings, epaper) }
}

@Composable
private fun SearchBarContent(search: SearchController, settings: ReaderSettings, epaper: Boolean) {
    val focus = remember { FocusRequester() }
    LaunchedEffect(Unit) { focus.requestFocus() }
    val noMatches = stringResource(R.string.no_matches)
    Column(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surface).padding(horizontal = 12.dp, vertical = 8.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            OutlinedTextField(
                value = search.query,
                onValueChange = { search.query = it },
                modifier = Modifier.weight(1f).focusRequester(focus),
                singleLine = true,
                placeholder = { Text(stringResource(R.string.search_hint)) },
                suffix = { Text(search.countLabel(noMatches), color = MaterialTheme.colorScheme.onSurfaceVariant) },
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
                keyboardActions = KeyboardActions(onSearch = { search.step(1) }),
            )
            TextButton(onClick = { search.step(-1) }, enabled = search.state.count > 0) { Text("▲", fontSize = 18.sp) }
            TextButton(onClick = { search.step(1) }, enabled = search.state.count > 0) { Text("▼", fontSize = 18.sp) }
            TextButton(onClick = { search.close() }) { Text(stringResource(R.string.done), fontSize = 16.sp) }
        }
        Row(Modifier.padding(top = 6.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Chip(stringResource(R.string.match_case), settings.searchMatchCase, epaper) {
                settings.searchMatchCase = !settings.searchMatchCase
                search.run()
            }
            Chip(stringResource(R.string.whole_words), settings.searchWholeWords, epaper) {
                settings.searchWholeWords = !settings.searchWholeWords
                search.run()
            }
            Chip(stringResource(R.string.ignore_accents), settings.searchIgnoreAccents, epaper) {
                settings.searchIgnoreAccents = !settings.searchIgnoreAccents
                search.run()
            }
        }
    }
}

@Composable
private fun Chip(text: String, on: Boolean, epaper: Boolean, onClick: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val shape = RoundedCornerShape(50)
    // E-paper: black and white only, the state shown by a filled chip.
    val fill = if (on) (if (epaper) scheme.onSurface else scheme.primaryContainer) else scheme.surface
    val ink = if (on) (if (epaper) scheme.surface else scheme.primary) else scheme.onSurfaceVariant
    Box(
        Modifier.background(fill, shape).border(1.dp, if (on) fill else scheme.outline, shape).clickable(onClick = onClick)
            .padding(horizontal = 12.dp, vertical = 6.dp),
    ) { Text(text, color = ink, fontSize = 14.sp) }
}

/** The matches: page and the line around each one, the current one marked. */
@Composable
fun SearchResults(search: SearchController, modifier: Modifier = Modifier) {
    val list = rememberLazyListState()
    val current = search.state.current
    LaunchedEffect(current) { if (current >= 0 && current < search.matches.size) list.animateScrollToItem(current) }
    val scheme = MaterialTheme.colorScheme
    Box(modifier.width(320.dp).fillMaxHeight().background(scheme.surface)) {
        LazyColumn(state = list) {
            itemsIndexed(search.matches, key = { _, m -> m.index }) { _, m ->
                Column(
                    Modifier.fillMaxWidth().background(if (m.index == current) scheme.primaryContainer else scheme.surface)
                        .clickable { search.show(m) }.padding(horizontal = 16.dp, vertical = 10.dp),
                ) {
                    Text(stringResource(R.string.page_n, m.page + 1), color = scheme.onSurfaceVariant, fontSize = 12.sp)
                    Text(
                        buildAnnotatedString {
                            append(m.before)
                            withStyle(SpanStyle(color = scheme.primary, fontWeight = FontWeight.Bold)) { append(m.match) }
                            append(m.after)
                        },
                        fontSize = 15.sp,
                        maxLines = 2,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                HorizontalDivider(color = scheme.outlineVariant)
            }
        }
        if (search.state.active && search.state.done && search.matches.isEmpty()) {
            Text(stringResource(R.string.no_matches), Modifier.align(Alignment.Center), color = scheme.onSurfaceVariant)
        }
    }
}
