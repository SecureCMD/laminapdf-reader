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
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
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
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay

/** The document's comments, collected while the list is open, and the one tapped on a page. */
class CommentsController(private val canvas: NativeCanvas) {
    var open by mutableStateOf(false)
        private set
    var state by mutableStateOf(CommentsState(false, false, 0, 0))
        private set
    val comments = mutableStateListOf<Comment>()
    var current by mutableIntStateOf(-1)
        private set

    /** The comment tapped on a page (or picked on e-paper), shown on its own. */
    var shown by mutableStateOf<Comment?>(null)
        private set

    fun open() {
        open = true
        canvas.loadComments()
    }

    fun close() {
        open = false
        current = -1
        if (shown == null) canvas.unmarkComment()
    }

    fun show(c: Comment) {
        current = c.index
        canvas.showComment(c.index)
    }

    /** Where the list covers the page (e-paper, narrow screens) it closes and the comment opens on its own. */
    fun pick(c: Comment) {
        show(c)
        open = false
        shown = c
    }

    fun tappedOnPage() {
        shown = canvas.comment(NativeCanvas.TAPPED_COMMENT)
    }

    fun closeShown() {
        shown = null
        if (!open) canvas.unmarkComment()
    }

    /** Takes the new comments; false once they are all in. */
    fun poll(): Boolean {
        val s = canvas.commentsState()
        if (s.count < comments.size) comments.clear()  // another document
        for (i in comments.size until s.count) canvas.comment(i)?.let { comments.add(it) }
        state = s
        return !s.done
    }
}

@Composable
fun CommentsEffects(comments: CommentsController) {
    LaunchedEffect(comments.open) {
        if (!comments.open) return@LaunchedEffect
        while (comments.poll()) delay(200)
    }
}

@Composable
fun commentKind(type: String): String = when (type) {
    "Text" -> stringResource(R.string.kind_note)
    "FreeText" -> stringResource(R.string.kind_text_box)
    "Highlight" -> stringResource(R.string.kind_highlight)
    "Underline" -> stringResource(R.string.kind_underline)
    "Squiggly" -> stringResource(R.string.kind_squiggly)
    "StrikeOut" -> stringResource(R.string.kind_strikeout)
    "Ink" -> stringResource(R.string.kind_drawing)
    "Square" -> stringResource(R.string.kind_rectangle)
    "Circle" -> stringResource(R.string.kind_ellipse)
    "Line" -> stringResource(R.string.kind_line)
    "Polygon", "PolyLine" -> stringResource(R.string.kind_shape)
    "Stamp" -> stringResource(R.string.kind_stamp)
    "Caret" -> stringResource(R.string.kind_insertion)
    "FileAttachment" -> stringResource(R.string.kind_attachment)
    "Sound" -> stringResource(R.string.kind_sound)
    else -> type
}

private fun byline(author: String, date: String) = listOf(author, date).filter { it.isNotEmpty() }.joinToString(" · ")

@Composable
private fun CommentHeader(c: Comment, epaper: Boolean) {
    val scheme = MaterialTheme.colorScheme
    Row(verticalAlignment = Alignment.CenterVertically) {
        if (!epaper) {
            Box(
                Modifier.size(10.dp).background(c.color?.let { Color(0xFF000000.toInt() or it) } ?: scheme.outline, CircleShape),
            )
            Spacer(Modifier.width(6.dp))
        }
        Text(commentKind(c.type), fontWeight = FontWeight.SemiBold, fontSize = if (epaper) 19.sp else 15.sp)
        if (c.state.isNotEmpty()) {
            Text(
                c.state,
                Modifier.padding(start = 8.dp).background(scheme.surfaceVariant, CircleShape).padding(horizontal = 8.dp, vertical = 1.dp),
                fontSize = 12.sp,
            )
        }
        Spacer(Modifier.weight(1f))
        Text(stringResource(R.string.page_n, c.page + 1), color = scheme.onSurfaceVariant, fontSize = if (epaper) 16.sp else 12.sp)
    }
}

@Composable
private fun Replies(c: Comment, epaper: Boolean) {
    val scheme = MaterialTheme.colorScheme
    for (r in c.replies) {
        Column(
            Modifier.padding(top = 8.dp).drawBehind { drawLine(scheme.outline, Offset(0f, 0f), Offset(0f, size.height), 4f) }
                .padding(start = 12.dp),
        ) {
            val by = byline(r.author, r.date)
            if (by.isNotEmpty()) Text(by, color = scheme.onSurfaceVariant, fontSize = if (epaper) 16.sp else 12.sp)
            Text(r.text, fontSize = if (epaper) 18.sp else 14.sp)
        }
    }
}

/** The comments of the document, in page order, docked beside the page; a tap goes to one and marks it. */
@Composable
fun CommentsList(comments: CommentsController, modifier: Modifier = Modifier, onPick: (Comment) -> Unit = comments::show) {
    val scheme = MaterialTheme.colorScheme
    val list = rememberLazyListState()
    LaunchedEffect(comments.current) {
        val i = comments.comments.indexOfFirst { it.index == comments.current }
        if (i >= 0) list.animateScrollToItem(i)
    }
    Box(modifier.width(320.dp).fillMaxHeight().background(scheme.surface)) {
        LazyColumn(state = list) {
            items(comments.comments, key = { it.index }) { c ->
                val selected = c.index == comments.current
                Column(
                    Modifier.fillMaxWidth().background(if (selected) scheme.primaryContainer else scheme.surface)
                        .clickable { onPick(c) }.padding(horizontal = 16.dp, vertical = 10.dp),
                ) {
                    CommentHeader(c, epaper = false)
                    val by = byline(c.author, c.date)
                    if (by.isNotEmpty()) Text(by, color = scheme.onSurfaceVariant, fontSize = 12.sp)
                    if (c.text.isNotEmpty()) {
                        Text(c.text, fontSize = 15.sp, maxLines = if (selected) Int.MAX_VALUE else 3, overflow = TextOverflow.Ellipsis)
                    }
                    if (selected) {
                        Replies(c, epaper = false)
                    } else if (c.replies.isNotEmpty()) {
                        Text(pluralStringResource(R.plurals.replies, c.replies.size, c.replies.size), color = scheme.onSurfaceVariant, fontSize = 12.sp)
                    }
                }
                HorizontalDivider(color = scheme.outlineVariant)
            }
        }
        if (comments.comments.isEmpty()) {
            Text(
                stringResource(if (comments.state.done) R.string.no_comments else R.string.looking_for_comments),
                Modifier.align(Alignment.Center),
                color = scheme.onSurfaceVariant,
            )
        }
    }
}

/** One comment in full, with its replies. */
@Composable
fun CommentDialog(c: Comment, onClose: () -> Unit) {
    AlertDialog(
        modifier = Modifier.dialogEdge(),
        onDismissRequest = onClose,
        title = { CommentHeader(c, epaper = false) },
        text = {
            Column(Modifier.heightIn(max = 480.dp).verticalScroll(rememberScrollState())) {
                val by = byline(c.author, c.date)
                if (by.isNotEmpty()) Text(by, color = MaterialTheme.colorScheme.onSurfaceVariant, fontSize = 13.sp)
                if (c.subject.isNotEmpty()) Text(c.subject, Modifier.padding(top = 6.dp), fontWeight = FontWeight.Medium)
                if (c.text.isNotEmpty()) SelectionContainer { Text(c.text, Modifier.padding(top = 6.dp), fontSize = 16.sp) }
                Replies(c, epaper = false)
            }
        },
        confirmButton = { TextButton(onClick = onClose) { Text(stringResource(R.string.done)) } },
    )
}

private val Ink = Color(0xFF000000)
private val Grey = Color(0xFF555555)
private val Paper = Color(0xFFFFFFFF)
private val Row96 = 96.dp

/** E-paper comments: full screen and paged (never scrolls); a tap opens the comment below its page. */
@Composable
fun EpaperComments(comments: CommentsController, onClose: () -> Unit) {
    BoxWithConstraints(Modifier.fillMaxSize().background(Paper).safeDrawingPadding()) {
        val perPage = maxOf(1, ((maxHeight - 72.dp * 2) / Row96).toInt())
        val all = comments.comments
        val pages = maxOf(1, (all.size + perPage - 1) / perPage)
        var shown by remember(perPage) { mutableIntStateOf(0) }
        shown = shown.coerceIn(0, pages - 1)
        Column(Modifier.fillMaxSize()) {
            Row(Modifier.fillMaxWidth().height(72.dp).ruleBelow(), verticalAlignment = Alignment.CenterVertically) {
                Text(
                    stringResource(R.string.comments),
                    Modifier.weight(1f).padding(horizontal = 24.dp),
                    color = Ink,
                    fontSize = 22.sp,
                    fontWeight = FontWeight.Medium,
                )
                PanelButton(stringResource(R.string.close), onClose)
            }
            Column(Modifier.weight(1f)) {
                if (all.isEmpty()) {
                    Text(
                        stringResource(if (comments.state.done) R.string.no_comments else R.string.looking_for_comments),
                        Modifier.padding(24.dp),
                        color = Grey,
                        fontSize = 19.sp,
                    )
                }
                for (c in all.drop(shown * perPage).take(perPage)) {
                    Column(
                        Modifier.fillMaxWidth().height(Row96).clickable(interactionSource = null, indication = null) { comments.pick(c) }
                            .ruleBelow(Color(0xFFBBBBBB)).padding(horizontal = 24.dp, vertical = 10.dp),
                        verticalArrangement = Arrangement.Center,
                    ) {
                        CommentHeader(c, epaper = true)
                        val line = c.text.ifEmpty { byline(c.author, c.date) }
                        if (line.isNotEmpty()) Text(line, color = Ink, fontSize = 17.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
            }
            Row(
                Modifier.fillMaxWidth().height(72.dp).ruleAbove(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                PanelButton("‹", { if (shown > 0) shown-- }, enabled = shown > 0)
                Text(stringResource(R.string.page_of, shown + 1, pages), color = Ink, fontSize = 18.sp)
                PanelButton("›", { if (shown < pages - 1) shown++ }, enabled = shown < pages - 1)
            }
        }
    }
}

/** E-paper: one comment in the lower part of the screen, the marked page above it. */
@Composable
fun EpaperComment(c: Comment, onClose: () -> Unit) {
    Box(Modifier.fillMaxSize()) {
        Column(
            Modifier.align(Alignment.BottomCenter).fillMaxWidth().background(Paper).ruleAbove().safeDrawingPadding()
                .heightIn(max = 520.dp),
        ) {
            Row(Modifier.fillMaxWidth().height(72.dp), verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.weight(1f).padding(horizontal = 24.dp)) { CommentHeader(c, epaper = true) }
                PanelButton(stringResource(R.string.close), onClose)
            }
            // Long comments: the text is cut here rather than scrolled; the full text is in the list's order.
            Column(Modifier.padding(start = 24.dp, end = 24.dp, bottom = 24.dp)) {
                val by = byline(c.author, c.date)
                if (by.isNotEmpty()) Text(by, color = Grey, fontSize = 16.sp)
                if (c.subject.isNotEmpty()) Text(c.subject, color = Ink, fontSize = 18.sp, fontWeight = FontWeight.Medium)
                if (c.text.isNotEmpty()) Text(c.text, color = Ink, fontSize = 19.sp, maxLines = 10, overflow = TextOverflow.Ellipsis)
                Replies(c, epaper = true)
            }
        }
    }
}

@Composable
private fun PanelButton(text: String, onClick: () -> Unit, enabled: Boolean = true) {
    Box(
        Modifier.width(112.dp).fillMaxHeight().clickable(enabled = enabled, interactionSource = null, indication = null, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, color = if (enabled) Ink else Color(0xFFA0A0A0), fontSize = 20.sp)
    }
}

private fun Modifier.ruleBelow(color: Color = Ink) = drawBehind {
    drawLine(color, Offset(0f, size.height - 1f), Offset(size.width, size.height - 1f), 2f)
}

private fun Modifier.ruleAbove() = drawBehind { drawLine(Ink, Offset(0f, 1f), Offset(size.width, 1f), 2f) }
