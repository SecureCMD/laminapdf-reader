// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// Design tokens (light theme).
private val Accent = Color(0xFF1D5BD6)
private val AccentWeak = Color(0xFFE6EEFC)
private val TextMain = Color(0xFF1B1F24)
private val TextSoft = Color(0xFF5B6470)

/**
 * Which items of an outline are expanded: those the document opens by default, plus the ancestors of the
 * section being read (the tree opens to it).
 */
class OutlineTree(val items: List<OutlineItem>) {
    var expanded by mutableStateOf(items.indices.filter { items[it].open && items[it].childCount > 0 }.toSet())
        private set

    fun toggle(i: Int) {
        expanded = if (i in expanded) expanded - i else expanded + i
    }

    fun reveal(i: Int) {
        var p = if (i in items.indices) items[i].parent else -1
        val add = mutableSetOf<Int>()
        while (p >= 0) {
            add += p
            p = items[p].parent
        }
        if (!expanded.containsAll(add)) expanded = expanded + add
    }

    /** The items shown: those whose ancestors are all expanded. */
    fun visible(): List<Int> {
        val out = ArrayList<Int>(items.size)
        var i = 0
        while (i < items.size) {
            out += i
            // A collapsed item hides its whole subtree, which follows it directly.
            i = if (items[i].childCount > 0 && i !in expanded) skipSubtree(i) else i + 1
        }
        return out
    }

    private fun skipSubtree(i: Int): Int {
        val depth = items[i].depth
        var k = i + 1
        while (k < items.size && items[k].depth > depth) k++
        return k
    }
}

/** The outline as a tree that scrolls: rows indented by depth, the current section highlighted. */
@Composable
fun ContentsList(tree: OutlineTree, current: Int, onPick: (OutlineItem) -> Unit, modifier: Modifier = Modifier) {
    val rows = tree.visible()
    val state = rememberLazyListState()
    // Opens to the current section and scrolls it into view (when the section changes, too).
    LaunchedEffect(current) {
        if (current >= 0) {
            tree.reveal(current)
            val row = tree.visible().indexOf(current)
            if (row >= 0 && state.layoutInfo.visibleItemsInfo.none { it.index == row }) state.scrollToItem(maxOf(0, row - 2))
        }
    }
    LazyColumn(modifier, state = state) {
        itemsIndexed(rows, key = { _, i -> i }) { _, i ->
            val item = tree.items[i]
            val selected = i == current
            val enabled = item.page >= 0
            Row(
                Modifier.fillMaxWidth().heightIn(min = 48.dp)
                    .background(if (selected) AccentWeak else Color.Transparent)
                    .clickable(enabled = enabled, role = Role.Button) { onPick(item) }
                    .alpha(if (enabled) 1f else 0.38f)
                    .padding(start = (8 + 16 * item.depth).dp, end = 16.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                if (item.childCount > 0) {
                    val open = i in tree.expanded
                    Box(
                        Modifier.width(40.dp).heightIn(min = 48.dp).clickable(role = Role.Button) { tree.toggle(i) },
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(if (open) "▾" else "▸", color = TextSoft, fontSize = 18.sp)
                    }
                } else {
                    Spacer(Modifier.width(40.dp))
                }
                Text(
                    item.title,
                    Modifier.weight(1f).padding(vertical = 10.dp),
                    color = if (selected) Accent else TextMain,
                    fontSize = 15.sp,
                    fontWeight = if (item.depth == 0) FontWeight.Medium else FontWeight.Normal,
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                )
                Text(
                    item.label,
                    Modifier.padding(start = 12.dp),
                    color = if (selected) Accent else TextSoft,
                    fontSize = 14.sp,
                    style = TextStyle(fontFeatureSettings = "tnum"),
                    maxLines = 1,
                )
            }
        }
    }
}

/** The side sheet that holds the contents: docked beside the page on wide screens, over it otherwise. */
@Composable
fun ContentsSheet(
    tree: OutlineTree,
    current: Int,
    onPick: (OutlineItem) -> Unit,
    modifier: Modifier = Modifier,
    thumbnails: PageThumbnails? = null,
    pageCount: Int = 0,
    onPickPage: ((Int) -> Unit)? = null,
) {
    Column(modifier.width(320.dp).fillMaxHeight().background(Color.White)) {
        if (thumbnails != null && onPickPage != null && pageCount > 0) {
            val version = thumbnails.version  // recomposes as thumbnails finish rendering
            LazyRow(
                Modifier.fillMaxWidth().height(150.dp).padding(top = 8.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                items(count = pageCount) { p ->
                    val bmp = remember(p, version) { thumbnails.get(p) }
                    Column(Modifier.width(96.dp).clickable { onPickPage(p) }, horizontalAlignment = Alignment.CenterHorizontally) {
                        if (bmp != null) {
                            Image(bmp.asImageBitmap(), contentDescription = null, modifier = Modifier.height(120.dp))
                        } else {
                            Box(Modifier.height(120.dp).width(84.dp).background(Color(0xFFE8E8EC)))
                        }
                        Text("${p + 1}", fontSize = 11.sp, color = TextSoft)
                    }
                }
            }
        }
        Text(
            stringResource(R.string.outline),
            Modifier.padding(start = 24.dp, top = 16.dp, bottom = 8.dp),
            color = TextSoft,
            fontSize = 14.sp,
            fontWeight = FontWeight.Medium,
        )
        ContentsList(tree, current, onPick, Modifier.weight(1f))
    }
}

// E-paper tokens: black on white, no motion, targets of at least 72 dp.
private val Ink = Color(0xFF000000)
private val Grey = Color(0xFF555555)
private val Paper = Color(0xFFFFFFFF)
private val Row72 = 72.dp

/**
 * E-paper contents: full screen and paged (never scrolls). The current section is inverted; previous and
 * next buttons turn the list's pages, and it opens on the page that holds the current section.
 */
@Composable
fun EpaperContents(tree: OutlineTree, current: Int, onPick: (OutlineItem) -> Unit, onClose: () -> Unit) {
    LaunchedEffect(current) { if (current >= 0) tree.reveal(current) }
    val rows = tree.visible()
    BoxWithConstraints(Modifier.fillMaxSize().background(Paper).safeDrawingPadding()) {
        val perPage = maxOf(1, ((maxHeight - Row72 * 2) / Row72).toInt())
        val pages = maxOf(1, (rows.size + perPage - 1) / perPage)
        var shown by remember(perPage) { mutableIntStateOf(maxOf(0, rows.indexOf(current)) / perPage) }
        // The section being read arrives just after the list opens: show the page that holds it.
        LaunchedEffect(current, perPage) { if (current >= 0) shown = maxOf(0, tree.visible().indexOf(current)) / perPage }
        shown = shown.coerceIn(0, pages - 1)
        Column(Modifier.fillMaxSize()) {
            Row(Modifier.fillMaxWidth().height(Row72).rule(), verticalAlignment = Alignment.CenterVertically) {
                Text(
                    stringResource(R.string.contents),
                    Modifier.weight(1f).padding(horizontal = 24.dp),
                    color = Ink,
                    fontSize = 22.sp,
                    fontWeight = FontWeight.Medium,
                )
                EpaperButton(stringResource(R.string.close), onClose)
            }
            Column(Modifier.weight(1f)) {
                for (i in rows.drop(shown * perPage).take(perPage)) {
                    val item = tree.items[i]
                    val selected = i == current
                    val fg = if (selected) Paper else Ink
                    Row(
                        Modifier.fillMaxWidth().height(Row72).background(if (selected) Ink else Paper)
                            .clickable(enabled = item.page >= 0, interactionSource = null, indication = null) { onPick(item) }
                            .padding(start = (16 + 24 * item.depth).dp, end = 24.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        if (item.childCount > 0) {
                            Box(
                                Modifier.width(56.dp).fillMaxHeight()
                                    .clickable(interactionSource = null, indication = null) { tree.toggle(i) },
                                contentAlignment = Alignment.Center,
                            ) {
                                Text(if (i in tree.expanded) "▾" else "▸", color = fg, fontSize = 22.sp)
                            }
                        } else {
                            Spacer(Modifier.width(56.dp))
                        }
                        Text(
                            item.title,
                            Modifier.weight(1f),
                            color = if (item.page >= 0) fg else Grey,
                            fontSize = 19.sp,
                            fontWeight = if (item.depth == 0) FontWeight.Medium else FontWeight.Normal,
                            maxLines = 2,
                            overflow = TextOverflow.Ellipsis,
                        )
                        Text(item.label, Modifier.padding(start = 16.dp), color = fg, fontSize = 18.sp, style = TextStyle(fontFeatureSettings = "tnum"))
                    }
                }
            }
            Row(
                Modifier.fillMaxWidth().height(Row72).ruleAbove(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                EpaperButton("‹", { if (shown > 0) shown-- }, enabled = shown > 0)
                Text(stringResource(R.string.page_of, shown + 1, pages), color = Ink, fontSize = 18.sp)
                EpaperButton("›", { if (shown < pages - 1) shown++ }, enabled = shown < pages - 1)
            }
        }
    }
}

@Composable
private fun EpaperButton(text: String, onClick: () -> Unit, enabled: Boolean = true) {
    Box(
        Modifier.width(96.dp).fillMaxHeight().clickable(enabled = enabled, interactionSource = null, indication = null, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, color = if (enabled) Ink else Color(0xFFA0A0A0), fontSize = 20.sp)
    }
}

private fun Modifier.rule() = drawBehind {
    val w = 2.dp.toPx()
    drawLine(Ink, Offset(0f, size.height - w / 2), Offset(size.width, size.height - w / 2), w)
}

private fun Modifier.ruleAbove() = drawBehind {
    val w = 2.dp.toPx()
    drawLine(Ink, Offset(0f, w / 2), Offset(size.width, w / 2), w)
}
