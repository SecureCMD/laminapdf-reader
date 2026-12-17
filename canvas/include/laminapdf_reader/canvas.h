// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

/* The shared document canvas: layout, gestures and their physics, tile scheduling and compositing.
 *
 * Threads. lpr_canvas_touch and lpr_canvas_request_* are called on the UI thread. lpr_canvas_gpu_*,
 * lpr_canvas_resize and lpr_canvas_draw are called on the thread that owns the graphics context (the
 * compositor thread). The wake callback may be called on any thread: it asks the shell for a frame.
 * Nothing runs at rest: the canvas asks for frames only while something moves or a tile is ready. */
#ifndef LAMINAPDF_READER_CANVAS_H
#define LAMINAPDF_READER_CANVAS_H

#include <stdint.h>

#include <laminapdf_reader/reader.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lpr_canvas lpr_canvas;

typedef struct lpr_canvas_options {
    uint32_t size;
    int threads;              /* render workers, below normal priority; 0 = cores - 2 (at least 1)        */
    int tile_size;            /* tile edge in pixels; 0 = 512                                             */
    int64_t cache_bytes;      /* GPU memory for tiles; 0 = 192 MiB                                        */
    float density;            /* device pixels per density-independent pixel (1 dp = 1/160 in); 0 = 1     */
    void (*wake)(void* user); /* asks the shell for a frame; any thread                               */
    void* wake_user;
} lpr_canvas_options;

void lpr_canvas_options_init(lpr_canvas_options* options);
lpr_status lpr_canvas_create(lpr_core* core, const lpr_canvas_options* options, lpr_canvas** out);
/* Call after lpr_canvas_gpu_detach. */
void lpr_canvas_destroy(lpr_canvas* canvas);

/* Opens a document in the canvas, replacing the previous one. The descriptor stays the caller's. */
lpr_status lpr_canvas_open_fd(lpr_canvas* canvas, int fd, const char* password);
lpr_status lpr_canvas_open_file(lpr_canvas* canvas, const char* path, const char* password);
int lpr_canvas_page_count(const lpr_canvas* canvas);

/* ---- compositor thread ---------------------------------------------------------------------------- */

/* With the OpenGL ES 3 context current: creates the GPU resources. */
lpr_status lpr_canvas_gpu_attach(lpr_canvas* canvas);
/* With the context still current, or after it was lost (then GPU objects are only forgotten). */
void lpr_canvas_gpu_detach(lpr_canvas* canvas, int context_lost);
void lpr_canvas_resize(lpr_canvas* canvas, int width_px, int height_px);
/* Draws one frame for the vsync time given (nanoseconds, monotonic). Returns nonzero when the canvas
   wants another frame right after this one (an animation is running or tiles wait for upload). */
int lpr_canvas_draw(lpr_canvas* canvas, int64_t frame_time_ns);

/* ---- input (UI thread) ---------------------------------------------------------------------------- */

/* The pointers that are down after a touch event, in pixels of the canvas; count 0 when the last one
   went up. cancelled: the system took the gesture (no fling). */
void lpr_canvas_touch(lpr_canvas* canvas, int count, const int32_t* ids, const float* xy, int64_t time_ns,
                      int cancelled);

/* ---- diagnostics (developer overlay) -------------------------------------------------------------- */

typedef struct lpr_canvas_stats {
    uint32_t size;
    float frame_ms_last;   /* time spent in the last lpr_canvas_draw, less any wait for a free buffer  */
    float frame_ms_p95;    /* over the last 120 frames                                                 */
    float interval_ms_p95; /* time between consecutive frames while animating, last 120 frames         */
    int frames;            /* frames drawn since the document opened                                   */
    int janky_frames;      /* frames whose interval exceeded 1.5 times the median interval             */
    int tiles_cached;      /* tiles held on the GPU                                                    */
    int64_t cache_bytes;
    int tiles_queued; /* waiting for a worker                                                     */
    int tiles_rendering;
    int tiles_rendered;     /* since the document opened                                                */
    float render_ms_avg;    /* per tile, workers' wall time                                             */
    float upload_ms_last;   /* uploads in the last frame                                                */
    int pages_loaded;       /* engine pages held                                                        */
    float zoom;             /* device pixels per point                                                  */
    int first_visible_page; /* 0-based                                                                  */
    int level;              /* tile level drawn sharp                                                   */
} lpr_canvas_stats;

void lpr_canvas_stats_init(lpr_canvas_stats* stats);
void lpr_canvas_get_stats(lpr_canvas* canvas, lpr_canvas_stats* out);

#ifdef __cplusplus
}
#endif

#endif /* LAMINAPDF_READER_CANVAS_H */
