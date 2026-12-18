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
 * Nothing runs at rest: the canvas asks for frames only while something moves or a tile is ready.
 *
 * E-paper. With lpr_canvas_display.epaper set, a frame is presented only when it shows final content
 * (every visible tile at full quality), except for a light preview while fingers move; each presented
 * frame says which kind of screen update it needs, and the shell asks the panel for it. */
#ifndef LAMINAPDF_READER_CANVAS_H
#define LAMINAPDF_READER_CANVAS_H

#include <stdint.h>

#include <laminapdf_reader/reader.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lpr_canvas lpr_canvas;

/* Events for the shell, called on the UI thread from within lpr_canvas_touch and the commands. */
typedef enum lpr_canvas_event {
    LPR_EVENT_MENU = 1, /* a tap on the centre of a paged (or e-paper) screen: show or hide the menu    */
    LPR_EVENT_PAGE = 2  /* the page read changed; value is the new page, 0-based                        */
} lpr_canvas_event;

typedef struct lpr_canvas_options {
    uint32_t size;
    int threads;              /* render workers, below normal priority; 0 = cores - 2 (at least 1)        */
    int tile_size;            /* tile edge in pixels; 0 = 512                                             */
    int64_t cache_bytes;      /* GPU memory for tiles; 0 = 192 MiB                                        */
    float density;            /* device pixels per density-independent pixel (1 dp = 1/160 in); 0 = 1     */
    void (*wake)(void* user); /* asks the shell for a frame; any thread                               */
    void* wake_user;
    void (*event)(void* user, lpr_canvas_event event, int value); /* UI thread; may be null           */
    void* event_user;
} lpr_canvas_options;

void lpr_canvas_options_init(lpr_canvas_options* options);
lpr_status lpr_canvas_create(lpr_core* core, const lpr_canvas_options* options, lpr_canvas** out);
/* Call after lpr_canvas_gpu_detach. */
void lpr_canvas_destroy(lpr_canvas* canvas);

/* Opens a document in the canvas, replacing the previous one. The descriptor stays the caller's. */
lpr_status lpr_canvas_open_fd(lpr_canvas* canvas, int fd, const char* password);
lpr_status lpr_canvas_open_file(lpr_canvas* canvas, const char* path, const char* password);
int lpr_canvas_page_count(const lpr_canvas* canvas);

/* ---- reading and display (UI thread) -------------------------------------------------------------- */

/* Paged: one page fills the screen; taps on the left and right thirds and swipes turn pages, the centre
   sends LPR_EVENT_MENU, and a zoomed page is read in steps of one screen. Otherwise one continuous strip. */
void lpr_canvas_set_paged(lpr_canvas* canvas, int paged);
/* Paged: whether taps on the side zones turn pages (on by default; off when pages turn with keys only). */
void lpr_canvas_set_tap_turns(lpr_canvas* canvas, int on);
/* Next (+1) or previous (-1) screen in reading order (page keys, volume keys). */
void lpr_canvas_turn(lpr_canvas* canvas, int delta);
void lpr_canvas_go_to_page(lpr_canvas* canvas, int page);
/* The page read, 0-based: the page on screen when paged, else the first page at the top of the screen. */
int lpr_canvas_current_page(lpr_canvas* canvas);
/* Zoom by a factor around the centre of the screen (keyboard and menu zoom). */
void lpr_canvas_zoom_by(lpr_canvas* canvas, float factor);
/* Zoom to the whole page (paged) or to the width of the pages (continuous). */
void lpr_canvas_fit(lpr_canvas* canvas);

typedef struct lpr_canvas_display {
    uint32_t size;
    int epaper;              /* final content only, no motion; frames carry a screen update kind          */
    int full_refresh_every;  /* e-paper: quality updates between full refreshes; 0 = never                */
    int full_refresh_flash;  /* e-paper without a panel interface: a full refresh shows one black frame,
                                then the page (the panel redraws every pixel and clears ghosting)        */
    float text_darkness;     /* 0 = as rendered, up to 3 = darkest (thin lines and grey text darker)      */
    float saturation;        /* 1 = as rendered; above 1 for colour e-paper                               */
    int preview_interval_ms; /* e-paper: least time between previews while fingers move; 0 = default    */
} lpr_canvas_display;

void lpr_canvas_display_init(lpr_canvas_display* display);
void lpr_canvas_set_display(lpr_canvas* canvas, const lpr_canvas_display* display);
/* Presents the screen again; full: clear ghosting on e-paper (after a menu closes, or on request). */
void lpr_canvas_refresh(lpr_canvas* canvas, int full);

/* Memory pressure (Android onTrimMemory, iOS memory warnings): frees what the screen does not show. level 1
   (moderate, or the app is in the background) keeps a small engine cache, level 2 (critical) none. GPU tiles
   off screen go at the next frame. May wait for a tile render to finish: not from the UI thread. */
void lpr_canvas_trim(lpr_canvas* canvas, int level);

/* ---- compositor thread ---------------------------------------------------------------------------- */

/* With the OpenGL ES 3 context current: creates the GPU resources. */
lpr_status lpr_canvas_gpu_attach(lpr_canvas* canvas);
/* With the context still current, or after it was lost (then GPU objects are only forgotten). */
void lpr_canvas_gpu_detach(lpr_canvas* canvas, int context_lost);
void lpr_canvas_resize(lpr_canvas* canvas, int width_px, int height_px);
/* Screen update kinds for e-paper panels; LPR_UPDATE_NORMAL on other screens. */
typedef enum lpr_update {
    LPR_UPDATE_NORMAL = 0,
    LPR_UPDATE_FAST = 1,    /* a preview while fingers move: speed over quality                          */
    LPR_UPDATE_QUALITY = 2, /* final content, partial update without a flash                             */
    LPR_UPDATE_FULL = 3     /* final content with a full refresh that clears ghosting                    */
} lpr_update;

/* Bits returned by lpr_canvas_draw. */
#define LPR_DRAW_AGAIN 1u   /* call again at the next vsync (animation, preview, tiles to upload)          */
#define LPR_DRAW_PRESENT 2u /* a frame was drawn: present it; otherwise leave the screen as it is          */
/* The update kind of a presented frame, from the bits lpr_canvas_draw returned. */
lpr_update lpr_canvas_draw_update(unsigned draw_result);

/* Runs the compositor for the vsync time given (nanoseconds, monotonic): uploads finished tiles and
   draws a frame when one should be shown. Returns LPR_DRAW_* bits. */
unsigned lpr_canvas_draw(lpr_canvas* canvas, int64_t frame_time_ns);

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
    int presents;           /* frames presented since the document opened                               */
    int full_refreshes;     /* of which full refreshes (e-paper)                                        */
    float settle_ms_last;   /* e-paper: from the end of input to the final frame, last time             */
} lpr_canvas_stats;

void lpr_canvas_stats_init(lpr_canvas_stats* stats);
void lpr_canvas_get_stats(lpr_canvas* canvas, lpr_canvas_stats* out);

#ifdef __cplusplus
}
#endif

#endif /* LAMINAPDF_READER_CANVAS_H */
