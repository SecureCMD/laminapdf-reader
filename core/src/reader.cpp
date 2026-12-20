// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "laminapdf_reader/reader.h"

#include <laminapdf/laminapdf.h>

#include "core_internal.h"

#include <cstring>
#include <new>

struct lpr_core {
    lp_context* engine = nullptr;
};

namespace {

lpr_status fromEngine(lp_status s) {
    switch (s) {
        case LP_OK: return LPR_OK;
        case LP_ERR_ARGUMENT: return LPR_ERR_ARGUMENT;
        case LP_ERR_IO: return LPR_ERR_IO;
        case LP_ERR_FORMAT: return LPR_ERR_FORMAT;
        case LP_ERR_PASSWORD: return LPR_ERR_PASSWORD;
        case LP_ERR_MEMORY: return LPR_ERR_MEMORY;
        default: return LPR_ERR_INTERNAL;
    }
}

bool validSummary(const lpr_document_summary* s) {
    return s && s->size >= sizeof(lpr_document_summary);
}

lpr_status summarize(lp_document* doc, lpr_document_summary* out) {
    lp_document_info info;
    lp_document_info_init(&info);
    lp_status s = lp_document_get_info(doc, &info);
    if (s == LP_OK) s = lp_document_fingerprint(doc, out->fingerprint);
    if (s == LP_OK) {
        out->page_count = info.page_count;
        out->encrypted = info.encrypted;
        out->repaired = info.repaired;
    }
    lp_document_close(doc);
    return fromEngine(s);
}

constexpr size_t kEngineCacheBytes = size_t(64) << 20;  // decoded images kept per document

}  // namespace

extern "C" {

lp_context* lpr_core_engine(lpr_core* core) {
    return core ? core->engine : nullptr;
}

lpr_status lpr_status_from_engine(lp_status s) {
    return fromEngine(s);
}

const char* lpr_version_string(void) {
    return LPR_VERSION_STRING;
}

const char* lpr_engine_version_string(void) {
    return lp_version_string();
}

lpr_status lpr_core_create(lpr_core** out) {
    if (!out) return LPR_ERR_ARGUMENT;
    *out = nullptr;
    auto* core = new (std::nothrow) lpr_core;
    if (!core) return LPR_ERR_MEMORY;
    lp_context_options o;
    lp_context_options_init(&o);
    o.cache_budget = kEngineCacheBytes;  // decoded images per document; without a budget they stay until trimmed
#ifdef __ANDROID__
    // Substitutes for fonts that are not embedded: the engine tries Liberation names, then this directory's
    // system fonts (Roboto, NotoSerif, DroidSansMono).
    o.font_dir = "/system/fonts";
#endif
    lp_status s = lp_context_create(&o, &core->engine);
    if (s != LP_OK) {
        delete core;
        return fromEngine(s);
    }
    *out = core;
    return LPR_OK;
}

void lpr_core_destroy(lpr_core* core) {
    if (!core) return;
    lp_context_destroy(core->engine);
    delete core;
}

void lpr_document_summary_init(lpr_document_summary* summary) {
    if (!summary) return;
    std::memset(summary, 0, sizeof *summary);
    summary->size = sizeof *summary;
}

lpr_status lpr_summarize_file(lpr_core* core, const char* path, const char* password, lpr_document_summary* out) {
    if (!core || !path || !validSummary(out)) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    lp_status s = lp_document_open_file(core->engine, path, password, &doc);
    if (s != LP_OK) return fromEngine(s);
    return summarize(doc, out);
}

lpr_status lpr_summarize_memory(lpr_core* core, const void* data, size_t length, const char* password,
                                lpr_document_summary* out) {
    if (!core || !data || !validSummary(out)) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    lp_status s = lp_document_open_memory(core->engine, data, length, password, nullptr, nullptr, &doc);
    if (s != LP_OK) return fromEngine(s);
    return summarize(doc, out);
}

}  // extern "C"
