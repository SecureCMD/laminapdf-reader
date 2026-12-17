// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "laminapdf_reader/canvas.h"

#include <laminapdf/laminapdf.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>
#include <unordered_map>
#include <vector>

#include "backend.h"
#include "camera.h"
#include "canvas_internal.h"
#include "core_internal.h"
#include "layout.h"
#include "scheduler.h"
#include "tiles.h"

using namespace lpr::canvas;

namespace {

constexpr uint32_t kBackground = 0xFFE8E8EC;  // around the pages
constexpr uint32_t kPaper = 0xFFFFFFFF;       // a page whose tiles are not ready
constexpr double kUploadBudgetMs = 2.5;       // at least one tile per frame is uploaded
constexpr int kStatsWindow = 120;

double seconds(int64_t ns) {
    return double(ns) / 1e9;
}

double msSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

float percentile(std::vector<float> v, double p) {
    if (v.empty()) return 0;
    const size_t i = std::min(v.size() - 1, size_t(p * double(v.size())));
    std::nth_element(v.begin(), v.begin() + long(i), v.end());
    return v[i];
}

struct GpuTile {
    uint32_t texture = 0;
    int64_t bytes = 0;
    uint64_t lastFrame = 0;
};

}  // namespace

struct lpr_canvas {
    lpr_core* core = nullptr;
    lpr_canvas_options options{};
    lp_document* doc = nullptr;
    std::vector<PageSpec> pages;
    Layout layout;
    std::unique_ptr<Scheduler> scheduler;

    // Document, pages and layout change only when a document is opened, under docMutex; the compositor holds
    // it for a whole frame. Lock order: docMutex, then inputMutex.
    mutable std::mutex docMutex;
    uint64_t docGeneration = 0, drawnGeneration = 0;

    // Camera and gestures: written on the UI thread, read on the compositor thread.
    std::mutex inputMutex;
    Camera camera;

    // Compositor thread only.
    std::unique_ptr<Backend> backend;
    std::unordered_map<TileKey, GpuTile, TileKeyHash> gpu;
    int64_t gpuBytes = 0;
    uint64_t frame = 0;
    std::vector<TileKey> lastWanted;
    std::vector<RenderedTile> uploads;
    int64_t lastFrameNs = 0;
    std::array<float, kStatsWindow> frameMs{}, intervalMs{};
    int statsCount = 0, intervalCount = 0, janky = 0;
    float uploadMsLast = 0;
    double zoom = 1;
    int firstVisible = 0, level = 0;

    std::mutex statsMutex;  // guards the copies read by lpr_canvas_get_stats
    lpr_canvas_stats published{};
};

namespace {

void closeDocument(lpr_canvas* c) {
    c->scheduler->setDocument(nullptr, {});
    if (c->doc) lp_document_close(c->doc);
    c->doc = nullptr;
    c->pages.clear();
}

lpr_status adopt(lpr_canvas* c, lp_document* doc) {
    std::vector<PageSpec> pages;
    std::vector<double> widths, heights;
    lp_document_info info;
    lp_document_info_init(&info);
    lp_document_get_info(doc, &info);
    if (!info.pages_complete) lp_document_complete_pages(doc);
    lp_document_get_info(doc, &info);
    for (int i = 0; i < info.page_count; ++i) {
        PageSpec s{};
        lp_page_box_init(&s.box);
        if (lp_document_page_box(doc, i, &s.box) != LP_OK) {
            s.box.x0 = 0, s.box.y0 = 0, s.box.x1 = 612, s.box.y1 = 792;
        }
        const double w = std::abs(s.box.x1 - s.box.x0), h = std::abs(s.box.y1 - s.box.y0);
        const bool turned = s.box.rotate == 90 || s.box.rotate == 270;
        s.width = std::max(1.0, turned ? h : w);
        s.height = std::max(1.0, turned ? w : h);
        widths.push_back(s.width);
        heights.push_back(s.height);
        pages.push_back(s);
    }
    {
        std::lock_guard<std::mutex> docLock(c->docMutex);
        closeDocument(c);
        c->doc = doc;
        c->pages = pages;
        {
            std::lock_guard<std::mutex> lock(c->inputMutex);
            c->layout.set(widths, heights);
            c->camera.setLayout(&c->layout);
            c->camera.fitWidth();
        }
        c->scheduler->setDocument(doc, std::move(pages));
        ++c->docGeneration;  // the compositor drops the previous document's tiles
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    return LPR_OK;
}

int baseLevel(const lpr_canvas* c) {
    // A whole-page fallback about 256 pixels wide (one tile), kept for every visible page.
    const double w = std::max(1.0, c->layout.width() - 2 * Layout::kGap);
    return std::clamp(int(std::floor(2 * std::log2(256.0 / w))), kMinLevel, kMaxLevel);
}

void uploadTiles(lpr_canvas* c) {
    const auto start = std::chrono::steady_clock::now();
    c->uploads.clear();
    while (msSince(start) < kUploadBudgetMs) {
        const size_t before = c->uploads.size();
        c->scheduler->takeCompleted(c->uploads, 1);
        if (c->uploads.size() == before) break;
        RenderedTile& t = c->uploads.back();
        if (!c->backend) continue;
        const uint32_t tex = c->backend->createTexture(t.width, t.height, t.pixels.data());
        if (!tex) continue;
        auto [it, inserted] = c->gpu.try_emplace(t.key);
        if (!inserted) {
            c->backend->destroyTexture(it->second.texture);
            c->gpuBytes -= it->second.bytes;
        }
        it->second = {tex, int64_t(t.width) * t.height * 4, c->frame};
        c->gpuBytes += it->second.bytes;
    }
    c->uploadMsLast = float(msSince(start));
}

void evict(lpr_canvas* c) {
    const int64_t budget = c->options.cache_bytes;
    while (c->gpuBytes > budget) {
        auto victim = c->gpu.end();
        for (auto it = c->gpu.begin(); it != c->gpu.end(); ++it)
            if (it->second.lastFrame < c->frame &&
                (victim == c->gpu.end() || it->second.lastFrame < victim->second.lastFrame))
                victim = it;
        if (victim == c->gpu.end()) break;  // everything is on screen
        if (c->backend) c->backend->destroyTexture(victim->second.texture);
        c->gpuBytes -= victim->second.bytes;
        c->gpu.erase(victim);
    }
}

void publishStats(lpr_canvas* c, float frameMs) {
    c->frameMs[size_t(c->statsCount % kStatsWindow)] = frameMs;
    ++c->statsCount;
    const int nf = std::min(c->statsCount, kStatsWindow), ni = std::min(c->intervalCount, kStatsWindow);
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    s.frame_ms_last = frameMs;
    s.frame_ms_p95 = percentile(std::vector<float>(c->frameMs.begin(), c->frameMs.begin() + nf), 0.95);
    s.interval_ms_p95 = percentile(std::vector<float>(c->intervalMs.begin(), c->intervalMs.begin() + ni), 0.95);
    s.frames = c->statsCount;
    s.janky_frames = c->janky;
    s.tiles_cached = int(c->gpu.size());
    s.cache_bytes = c->gpuBytes;
    s.tiles_queued = c->scheduler->queued();
    s.tiles_rendering = c->scheduler->rendering();
    s.tiles_rendered = c->scheduler->rendered();
    s.render_ms_avg = float(c->scheduler->renderMsAverage());
    s.upload_ms_last = c->uploadMsLast;
    s.pages_loaded = c->scheduler->pagesLoaded();
    s.zoom = float(c->zoom);
    s.first_visible_page = c->firstVisible;
    s.level = c->level;
    std::lock_guard<std::mutex> lock(c->statsMutex);
    c->published = s;
}

void noteInterval(lpr_canvas* c, int64_t now, bool animating) {
    if (c->lastFrameNs && animating) {
        const float ms = float(double(now - c->lastFrameNs) / 1e6);
        if (ms > 0 && ms < 1000) {
            const int ni = std::min(c->intervalCount, kStatsWindow);
            if (ni >= 10) {
                const float median =
                    percentile(std::vector<float>(c->intervalMs.begin(), c->intervalMs.begin() + ni), 0.5);
                if (ms > 1.5f * median) ++c->janky;
            }
            c->intervalMs[size_t(c->intervalCount % kStatsWindow)] = ms;
            ++c->intervalCount;
        }
    }
    c->lastFrameNs = animating ? now : 0;
}

}  // namespace

extern "C" {

void lpr_canvas_options_init(lpr_canvas_options* o) {
    if (!o) return;
    std::memset(o, 0, sizeof *o);
    o->size = sizeof *o;
}

void lpr_canvas_stats_init(lpr_canvas_stats* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
}

lpr_status lpr_canvas_create(lpr_core* core, const lpr_canvas_options* options, lpr_canvas** out) {
    if (!core || !out || (options && options->size < sizeof(lpr_canvas_options))) return LPR_ERR_ARGUMENT;
    *out = nullptr;
    auto* c = new (std::nothrow) lpr_canvas;
    if (!c) return LPR_ERR_MEMORY;
    c->core = core;
    lpr_canvas_options_init(&c->options);
    if (options) c->options = *options;
    if (c->options.threads <= 0) c->options.threads = std::max(1, int(std::thread::hardware_concurrency()) - 2);
    if (c->options.tile_size <= 0) c->options.tile_size = 512;
    if (c->options.cache_bytes <= 0) c->options.cache_bytes = int64_t(192) << 20;
    if (!(c->options.density > 0)) c->options.density = 1;
    auto wake = c->options.wake;
    void* user = c->options.wake_user;
    c->scheduler = std::make_unique<Scheduler>(c->options.threads, c->options.tile_size, [wake, user] {
        if (wake) wake(user);
    });
    // Touch slop and fling thresholds scale with the screen density.
    c->camera.flingMinSpeed *= c->options.density;
    c->camera.flingStopSpeed *= c->options.density;
    c->camera.tapSlop *= c->options.density;
    c->camera.doubleTapSlop *= c->options.density;
    *out = c;
    return LPR_OK;
}

void lpr_canvas_destroy(lpr_canvas* c) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        closeDocument(c);
    }
    c->scheduler.reset();
    delete c;
}

lpr_status lpr_canvas_open_fd(lpr_canvas* c, int fd, const char* password) {
    if (!c) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    const lp_status s = lp_document_open_fd(lpr_core_engine(c->core), fd, password, &doc);
    if (s != LP_OK) return lpr_status_from_engine(s);
    return adopt(c, doc);
}

lpr_status lpr_canvas_open_file(lpr_canvas* c, const char* path, const char* password) {
    if (!c || !path) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    const lp_status s = lp_document_open_file(lpr_core_engine(c->core), path, password, &doc);
    if (s != LP_OK) return lpr_status_from_engine(s);
    return adopt(c, doc);
}

int lpr_canvas_page_count(const lpr_canvas* c) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    return int(c->pages.size());
}

lpr_status lpr_canvas_gpu_attach(lpr_canvas* c) {
    if (!c) return LPR_ERR_ARGUMENT;
    auto backend = createGlesBackend();
    if (!backend) return LPR_ERR_INTERNAL;
    attachBackend(c, std::move(backend));
    return LPR_OK;
}

void lpr_canvas_gpu_detach(lpr_canvas* c, int contextLost) {
    if (!c || !c->backend) return;
    if (contextLost)
        c->backend->contextLost();
    else
        for (auto& [k, t] : c->gpu) c->backend->destroyTexture(t.texture);
    c->gpu.clear();
    c->gpuBytes = 0;
    c->lastWanted.clear();  // tiles must come again
    c->backend.reset();
}

void lpr_canvas_resize(lpr_canvas* c, int w, int h) {
    if (!c) return;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    c->camera.resize(w, h);
}

void lpr_canvas_touch(lpr_canvas* c, int count, const int32_t* ids, const float* xy, int64_t timeNs, int cancelled) {
    if (!c || count < 0 || (count > 0 && (!ids || !xy))) return;
    std::vector<Pointer> p;
    p.reserve(size_t(count));
    for (int i = 0; i < count; ++i) p.push_back({ids[i], xy[2 * i], xy[2 * i + 1]});
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        c->camera.touch(p, seconds(timeNs), cancelled != 0);
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

int lpr_canvas_draw(lpr_canvas* c, int64_t frameTimeNs) {
    if (!c) return 0;
    const auto start = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> docLock(c->docMutex);
    if (c->drawnGeneration != c->docGeneration) {
        c->drawnGeneration = c->docGeneration;
        if (c->backend)
            for (auto& [k, t] : c->gpu) c->backend->destroyTexture(t.texture);
        c->gpu.clear();
        c->gpuBytes = 0;
        c->lastWanted.clear();
        c->statsCount = c->intervalCount = c->janky = 0;
        c->lastFrameNs = 0;
        c->frame = 0;
    }
    ++c->frame;
    Camera cam;
    bool animating;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        animating = c->camera.advance(seconds(frameTimeNs));
        cam = c->camera;
    }
    uploadTiles(c);

    const int T = c->options.tile_size;
    const Rect view = cam.visible();
    const double z = cam.zoom();
    const int target = levelFor(z);
    const int base = std::min(baseLevel(c), target);
    c->zoom = z;
    c->level = target;
    int first = 0, last = -1;
    c->layout.pagesIn(view.y, view.bottom(), &first, &last);
    c->firstVisible = first;

    auto toScreen = [&](const Rect& r, int* x, int* y, int* w, int* h) {
        const double x0 = std::round((r.x - view.x) * z), y0 = std::round((r.y - view.y) * z);
        const double x1 = std::round((r.right() - view.x) * z), y1 = std::round((r.bottom() - view.y) * z);
        *x = int(x0), *y = int(y0), *w = int(x1 - x0), *h = int(y1 - y0);
    };

    // Wanted tiles: sharp tiles on screen (nearest the centre first), then the fallbacks of the visible
    // pages, then fallbacks and sharp tiles of the next screen in the direction of travel.
    std::vector<TileKey> wanted;
    std::vector<std::pair<double, TileKey>> sharp;
    const double cxDoc = view.x + view.w / 2, cyDoc = view.y + view.h / 2;
    auto addTiles = [&](int page, int lvl, const Rect& area, std::vector<std::pair<double, TileKey>>& outv) {
        const Rect& pr = c->layout.page(page);
        const PageGrid g = pageGrid(c->pages[size_t(page)].box, pr.w, pr.h, lvl, T);
        const int tx0 = std::max(0, int(std::floor((area.x - pr.x) * g.scaleX / T)));
        const int ty0 = std::max(0, int(std::floor((area.y - pr.y) * g.scaleY / T)));
        const int tx1 = std::min(g.columns - 1, int(std::floor((area.right() - pr.x) * g.scaleX / T)));
        const int ty1 = std::min(g.rows - 1, int(std::floor((area.bottom() - pr.y) * g.scaleY / T)));
        for (int ty = ty0; ty <= ty1; ++ty)
            for (int tx = tx0; tx <= tx1; ++tx) {
                const Rect r = tileRect(pr, g, tx, ty, T);
                const double d = std::hypot(r.x + r.w / 2 - cxDoc, r.y + r.h / 2 - cyDoc);
                outv.push_back({d, TileKey{page, lvl, tx, ty}});
            }
    };

    // The first GL call of a frame may wait for a free buffer (vsync back-pressure): not counted as work.
    const auto beginStart = std::chrono::steady_clock::now();
    if (c->backend) c->backend->begin(cam.viewWidth(), cam.viewHeight(), kBackground);
    const double waitMs = msSince(beginStart);
    std::vector<std::pair<TileKey, uint32_t>> drawList;
    for (int i = first; i <= last; ++i) {
        const Rect& pr = c->layout.page(i);
        int x, y, w, h;
        toScreen(pr, &x, &y, &w, &h);
        if (c->backend) c->backend->fillRect(x, y, w, h, kPaper);
        // Everything cached for this page that is on screen, coarse first so that sharper tiles cover it.
        drawList.clear();
        for (auto& [k, t] : c->gpu) {
            if (k.page != i || k.level > target + 2) continue;
            const PageGrid g = pageGrid(c->pages[size_t(i)].box, pr.w, pr.h, k.level, T);
            if (!tileRect(pr, g, k.tx, k.ty, T).intersects(view)) continue;
            t.lastFrame = c->frame;
            drawList.push_back({k, t.texture});
        }
        std::stable_sort(drawList.begin(), drawList.end(),
                         [](const auto& a, const auto& b) { return a.first.level < b.first.level; });
        if (c->backend)
            for (const auto& [k, tex] : drawList) {
                const PageGrid g = pageGrid(c->pages[size_t(i)].box, pr.w, pr.h, k.level, T);
                toScreen(tileRect(pr, g, k.tx, k.ty, T), &x, &y, &w, &h);
                c->backend->drawTexture(tex, x, y, w, h);
            }
        addTiles(i, target, view, sharp);
    }
    if (c->backend) c->backend->end();

    std::sort(sharp.begin(), sharp.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (int i = first; i <= last; ++i) {
        std::vector<std::pair<double, TileKey>> b;
        addTiles(i, base, c->layout.page(i), b);
        for (auto& [d, k] : b) wanted.push_back(k);
    }
    for (auto& [d, k] : sharp) wanted.push_back(k);
    // Prefetch: one screen ahead in the direction of travel (down when at rest).
    const double dir = cam.velocityY() < 0 ? -1 : 1;
    const Rect ahead{view.x, view.y + dir * view.h, view.w, view.h};
    int pf0 = 0, pf1 = -1;
    c->layout.pagesIn(ahead.y, ahead.bottom(), &pf0, &pf1);
    std::vector<std::pair<double, TileKey>> pre;
    for (int i = pf0; i <= pf1; ++i) {
        addTiles(i, base, c->layout.page(i), pre);
        if (!animating) addTiles(i, target, ahead, pre);
    }
    for (auto& [d, k] : pre) wanted.push_back(k);
    // Mark cached tiles that are wanted as used, so that eviction keeps them; ask only for the rest.
    std::vector<TileKey> missing;
    for (const TileKey& k : wanted) {
        auto it = c->gpu.find(k);
        if (it != c->gpu.end())
            it->second.lastFrame = c->frame;
        else
            missing.push_back(k);
    }
    if (missing != c->lastWanted) {
        c->scheduler->submit(missing);
        c->lastWanted = missing;
    }
    evict(c);

    noteInterval(c, frameTimeNs, animating);
    publishStats(c, float(std::max(0.0, msSince(start) - waitMs)));
    return animating || c->scheduler->hasCompleted() ? 1 : 0;
}

void lpr_canvas_get_stats(lpr_canvas* c, lpr_canvas_stats* out) {
    if (!c || !out || out->size < sizeof(lpr_canvas_stats)) return;
    std::lock_guard<std::mutex> lock(c->statsMutex);
    *out = c->published;
}

}  // extern "C"

namespace lpr::canvas {

void attachBackend(lpr_canvas* c, std::unique_ptr<Backend> backend) {
    c->backend = std::move(backend);
    c->gpu.clear();
    c->gpuBytes = 0;
    c->lastWanted.clear();
}

void waitIdle(lpr_canvas* c) {
    while (c->scheduler->queued() > 0 || c->scheduler->rendering() > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

}  // namespace lpr::canvas
