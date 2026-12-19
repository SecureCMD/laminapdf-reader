// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

/* LaminaPDF Reader core: the C API the platform shells call.
 *
 * Conventions follow the engine's: opaque handles, a status code from every call that can fail, structs
 * that start with a 'size' field set by their _init function, and no ownership passing except where a
 * function says so. Functions are safe to call from any thread unless noted. */
#ifndef LAMINAPDF_READER_H
#define LAMINAPDF_READER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum lpr_status {
    LPR_OK = 0,
    LPR_ERR_ARGUMENT = 1, /* null handle or pointer, struct 'size' too small                            */
    LPR_ERR_IO = 2,       /* the file cannot be opened or read                                          */
    LPR_ERR_FORMAT = 3,   /* not a PDF, or damaged beyond repair                                        */
    LPR_ERR_PASSWORD = 4, /* encrypted: the password is missing or wrong                                */
    LPR_ERR_MEMORY = 5,
    LPR_ERR_INTERNAL = 6 /* any other engine failure                                                   */
} lpr_status;

/* Version of the core, e.g. "0.0.1". */
const char* lpr_version_string(void);
/* Version of the engine the core was built with, e.g. "0.5.0". */
const char* lpr_engine_version_string(void);

/* ---- core ------------------------------------------------------------------------------------------ */

/* One per process: owns the engine context. */
typedef struct lpr_core lpr_core;

lpr_status lpr_core_create(lpr_core** out);
void lpr_core_destroy(lpr_core* core);

/* ---- document summary ------------------------------------------------------------------------------ */

/* What the home screen and the recent files list need to know about a file, without loading pages. */
typedef struct lpr_document_summary {
    uint32_t size;
    int page_count;       /* as the file declares it                                                    */
    int encrypted;        /* nonzero when the file is encrypted (it opened with the password given)    */
    int repaired;         /* nonzero when the file was damaged and has been repaired for viewing        */
    char fingerprint[65]; /* identity of the file's bytes, 64 hexadecimal digits: the key for recent
                             files, remembered view state and stored passwords                         */
} lpr_document_summary;

void lpr_document_summary_init(lpr_document_summary* summary);

/* password may be NULL. On LPR_ERR_PASSWORD, ask the user and call again with a password. */
lpr_status lpr_summarize_file(lpr_core* core, const char* path, const char* password, lpr_document_summary* out);
/* The bytes are only read during the call. */
lpr_status lpr_summarize_memory(lpr_core* core, const void* data, size_t length, const char* password,
                                lpr_document_summary* out);

/* ---- thumbnails ------------------------------------------------------------------------------------ */

/* A picture of a document's first page for the library: width pixels wide, as tall as the page's shape asks.
   Pixels are premultiplied, 4 bytes each, rows of width * 4 bytes: B, G, R, A on Apple platforms and Windows,
   R, G, B, A elsewhere (the engine's native order). Opaque, over white. */
typedef struct lpr_thumbnail lpr_thumbnail;

lpr_status lpr_thumbnail_file(lpr_core* core, const char* path, const char* password, int width, lpr_thumbnail** out);
/* The descriptor stays the caller's and is only read during the call. */
lpr_status lpr_thumbnail_fd(lpr_core* core, int fd, const char* password, int width, lpr_thumbnail** out);
void lpr_thumbnail_close(lpr_thumbnail* thumbnail);
int lpr_thumbnail_width(const lpr_thumbnail* thumbnail);
int lpr_thumbnail_height(const lpr_thumbnail* thumbnail);
const void* lpr_thumbnail_pixels(const lpr_thumbnail* thumbnail);

#ifdef __cplusplus
}
#endif

#endif /* LAMINAPDF_READER_H */
