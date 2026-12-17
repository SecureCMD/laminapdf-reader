// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.ParcelFileDescriptor
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext

class MainActivity : ComponentActivity() {
    private var pending by mutableStateOf<Uri?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        // Debug builds: create the app's own files folder, where test documents are copied with adb.
        if (BuildConfig.DEBUG) getExternalFilesDir(null)
        pending = documentFrom(intent)
        setContent {
            MaterialTheme {
                var document by remember { mutableStateOf(pending) }
                LaunchedEffect(pending) { if (pending != null) document = pending }
                val doc = document
                if (doc == null) Home(onOpen = { document = it }) else Viewer(doc, onClose = { document = null; pending = null })
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        documentFrom(intent)?.let { pending = it }
    }

    /** A document given by another app, or (debug builds) a file named by the "path" extra. */
    private fun documentFrom(intent: Intent?): Uri? {
        if (intent == null) return null
        if (intent.action == Intent.ACTION_VIEW) return intent.data
        if (BuildConfig.DEBUG) intent.getStringExtra("path")?.let { return Uri.fromFile(File(it)) }
        return null
    }
}

@Composable
private fun Home(onOpen: (Uri) -> Unit) {
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> uri?.let(onOpen) }
    Column(
        Modifier.fillMaxSize().safeDrawingPadding().padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(stringResource(R.string.app_name), style = MaterialTheme.typography.headlineMedium)
        Text(stringResource(R.string.home_hint), Modifier.padding(top = 8.dp, bottom = 24.dp))
        Button(onClick = { picker.launch(arrayOf("application/pdf")) }) { Text(stringResource(R.string.open_file)) }
    }
}

@Composable
private fun Viewer(uri: Uri, onClose: () -> Unit) {
    val context = LocalContext.current
    val density = context.resources.displayMetrics.density
    val canvas = remember { NativeCanvas(density) }
    var status by remember { mutableStateOf<Int?>(null) }
    var overlay by remember { mutableStateOf(BuildConfig.DEBUG) }
    var view by remember { mutableStateOf<CanvasView?>(null) }

    LaunchedEffect(uri) {
        // Opening reads the file: off the main thread.
        status = withContext(Dispatchers.IO) { openDescriptor(context, uri)?.use { pfd -> canvas.open(pfd.fd) } ?: -1 }
        android.util.Log.i("LaminaReader", "open $uri: status $status, ${canvas.pageCount} pages")
    }
    DisposableEffect(Unit) {
        onDispose {
            // Stop the GL thread before the canvas goes.
            view?.onPause()
            view?.let { (it.parent as? android.view.ViewGroup)?.removeView(it) }
            canvas.release()
        }
    }
    BackHandler(onBack = onClose)

    Box(Modifier.fillMaxSize()) {
        AndroidView(factory = { ctx -> CanvasView(ctx, canvas).also { view = it } }, modifier = Modifier.fillMaxSize())
        when (status) {
            null, NativeCanvas.STATUS_OK -> {}
            NativeCanvas.STATUS_PASSWORD -> Message(stringResource(R.string.open_password))
            else -> Message(stringResource(R.string.open_failed))
        }
        Column(Modifier.align(Alignment.TopEnd).safeDrawingPadding().padding(8.dp), horizontalAlignment = Alignment.End) {
            TextButton(onClick = { overlay = !overlay }) { Text(stringResource(R.string.overlay)) }
            if (overlay) DeveloperOverlay(canvas)
        }
    }
}

@Composable
private fun Message(text: String) {
    Box(Modifier.fillMaxSize().padding(24.dp), contentAlignment = Alignment.Center) {
        Text(text, Modifier.background(Color.White).padding(16.dp))
    }
}

/** Diagnostics for performance work; polled four times a second while shown. */
@Composable
private fun DeveloperOverlay(canvas: NativeCanvas) {
    var text by remember { mutableStateOf("") }
    LaunchedEffect(canvas) {
        val s = FloatArray(NativeCanvas.STATS_SIZE)
        var tick = 0
        while (true) {
            canvas.stats(s)
            text = buildString {
                appendLine("frame %.1f ms  p95 %.1f".format(s[0], s[1]))
                appendLine("interval p95 %.1f ms  jank %d/%d".format(s[2], s[4].toInt(), s[3].toInt()))
                appendLine("tiles %d  %.0f MiB".format(s[5].toInt(), s[6]))
                appendLine("queue %d  busy %d  done %d".format(s[7].toInt(), s[8].toInt(), s[9].toInt()))
                appendLine("render %.1f ms/tile  upload %.1f ms".format(s[10], s[11]))
                appendLine("pages %d  zoom %.2f  level %d".format(s[12].toInt(), s[13], s[15].toInt()))
                append("page %d / %d".format(s[14].toInt() + 1, canvas.pageCount))
            }
            if (BuildConfig.DEBUG && tick++ % 8 == 0) android.util.Log.i("LaminaReader", text.replace('\n', '|'))
            delay(250)
        }
    }
    Text(
        text,
        Modifier.background(Color(0xCC000000)).padding(8.dp),
        color = Color.White,
        fontFamily = FontFamily.Monospace,
        fontSize = 11.sp,
        lineHeight = 14.sp,
    )
}

private fun openDescriptor(context: android.content.Context, uri: Uri): ParcelFileDescriptor? =
    try {
        if (uri.scheme == "file") {
            ParcelFileDescriptor.open(File(requireNotNull(uri.path)), ParcelFileDescriptor.MODE_READ_ONLY)
        } else {
            context.contentResolver.openFileDescriptor(uri, "r")
        }
    } catch (e: Exception) {
        android.util.Log.w("LaminaReader", "cannot open $uri", e)
        null
    }
