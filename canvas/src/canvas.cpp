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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__linux__)
#include <unistd.h>
#endif

#include "backend.h"
#include "camera.h"
#include "canvas_internal.h"
#include "core_internal.h"
#include "layout.h"
#include "scheduler.h"
#include "tiles.h"

using namespace lpr::canvas;

namespace {

constexpr uint32_t kBackground = 0xFFE8E8EC;           // around the pages
constexpr uint32_t kNightBackground = 0xFF121212;      // around the pages in night mode
constexpr uint32_t kEpaperBackground = 0xFFFFFFFF;     // e-paper: no grey band to flash
constexpr uint32_t kPaper = 0xFFFFFFFF;                // a page whose tiles are not ready
constexpr uint32_t kPaperNight = 0xFF000000;           // paper behind the tiles in night mode (inverted white)
constexpr size_t kTrimEngineBytes = size_t(16) << 20;  // decoded images kept per document under pressure
constexpr double kUploadBudgetBaseMs = 2.5;            // at least one tile per frame is uploaded
constexpr double kUploadBudgetHeadroomMs = 8.0;        // frames well under the vsync budget: upload more
constexpr double kUploadBudgetTightMs = 1.0;           // frames over budget: upload less
constexpr double kWaitUploadBudgetMs = 40;             // e-paper at rest, page not final: nothing moves on screen
constexpr int kStatsWindow = 120;
constexpr int64_t kPreviewIntervalNs = 60'000'000;   // e-paper default: at most ~16 previews a second
constexpr int64_t kSettleTimeoutNs = 2'000'000'000;  // e-paper: show what is ready if tiles take longer
constexpr float kDarknessGamma = 0.45f;              // gamma added per step of text darkness
constexpr int64_t kFlashNs = 200'000'000;            // e-paper: how long the black frame of a flash stays
constexpr uint32_t kFlash = 0xFF000000;
constexpr uint32_t kHighlight = 0x591D5BD6;           // search match highlight: accent blue, ~35% opaque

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

// What a presented frame showed, to tell whether the screen is out of date.
struct ViewKey {
    double x = 0, y = 0, zoom = 0;
    int width = 0, height = 0, page = -1;
    bool paged = false;
    bool operator==(const ViewKey&) const = default;
};

}  // namespace

struct lpr_canvas {
    lpr_core* core = nullptr;
    lpr_canvas_options options{};
    lp_document* doc = nullptr;
    std::shared_ptr<const std::vector<PageSpec>> pages;  // shared with the scheduler: one copy
    Layout layout;
    std::unique_ptr<Scheduler> scheduler;

    // Document, pages and layout change only when a document is opened or indexed, under docMutex; the
    // compositor holds it for a whole frame. Lock order: docMutex, then inputMutex.
    mutable std::mutex docMutex;
    uint64_t docGeneration = 0, drawnGeneration = 0;
    // Pages whose boxes have been read; the page tree of a document that opens before it is fully read
    // (a million-page file) is completed on this thread.
    std::atomic<int> pagesIndexed{0};
    std::atomic<int> loadPercent{0};  // progress of the page load in progress, 0..100
    std::atomic<bool> indexing{false};
    std::atomic<uint64_t> indexGen{0};
    std::thread indexer;
    lp_cancel* cancel = nullptr;
    std::atomic<int> pageCountValue{0};  // read by lpr_canvas_page_count without docMutex
    // Search worker (one per canvas) and the highlight quads (normalised to the displayed page).
    std::mutex searchMutex;
    std::thread searchThread;
    lp_cancel* searchToken = nullptr;
    std::mutex highlightMutex;
    int highlightPage = -1;
    std::vector<float> highlightQuads;

    // Camera, gestures and display settings: written on the UI thread, read on the compositor thread.
    std::mutex inputMutex;
    Camera camera;
    lpr_canvas_display display{};
    bool tapMenuWanted = false;  // continuous: the shell asked for a centre tap to open the menu
    bool spreadWanted = false;   // paged: two pages side by side (the layout only takes it when paged)
    bool refreshWanted = false, fullWanted = false;
    int lastDirection = 0;  // last page change: +1 forward, -1 backward

    // Compositor thread only.
    std::unique_ptr<Backend> backend;
    std::unordered_map<TileKey, GpuTile, TileKeyHash> gpu;
    int64_t gpuBytes = 0;
    uint64_t frame = 0;
    std::vector<TileKey> lastWanted;
    // Memory pressure: the screen's tiles and pages (render thread writes, trim reads), and a GPU trim request.
    std::mutex shownMutex;
    std::vector<TileKey> shownTiles;
    std::unordered_set<int> shownPages;
    std::atomic<bool> gpuTrimWanted{false};
    std::vector<RenderedTile> uploads;
    int64_t lastFrameNs = 0;
    std::array<float, kStatsWindow> frameMs{}, intervalMs{};
    int statsCount = 0, intervalCount = 0, janky = 0;
    float uploadMsLast = 0;
    double zoom = 1;
    int firstVisible = 0, level = 0;
    // Presentation (e-paper decides when a frame reaches the screen).
    ViewKey presented;
    bool presentedAny = false, presentedFast = false, presentedComplete = false, timedOut = false;
    int lastPresentedLevel = -1;  // level of the last complete frame (provisional layer while zooming)
    int64_t lastPresentNs = 0, settleStartNs = 0, flashUntilNs = 0;
    int qualitySinceFull = 0, presents = 0, fullRefreshes = 0;
    float settleMsLast = 0;

    std::mutex statsMutex;  // guards the copies read by lpr_canvas_get_stats
    lpr_canvas_stats published{};
};

struct lpr_outline {
    struct Item {
        std::string title, label;
        int depth = 0, parent = -1, childCount = 0, open = 0, page = -1;
        float y = 0;
    };
    std::vector<Item> items;
    uint64_t generation = 0;  // of the document it came from
};

namespace {

PageSpec pageSpecFor(lp_document* doc, int index) {
    PageSpec s{};
    lp_page_box_init(&s.box);
    if (lp_document_page_box(doc, index, &s.box) != LP_OK) {
        s.box.x0 = 0, s.box.y0 = 0, s.box.x1 = 612, s.box.y1 = 792;
    }
    const double w = std::abs(s.box.x1 - s.box.x0), h = std::abs(s.box.y1 - s.box.y0);
    const bool turned = s.box.rotate == 90 || s.box.rotate == 270;
    s.width = std::max(1.0, turned ? h : w);
    s.height = std::max(1.0, turned ? w : h);
    return s;
}

// Cancels and joins the search worker. Call without holding docMutex.
void stopSearch(lpr_canvas* c) {
    std::lock_guard<std::mutex> lock(c->searchMutex);
    if (c->searchToken) lp_cancel_fire(c->searchToken);
    if (c->searchThread.joinable()) c->searchThread.join();
    c->searchToken = nullptr;
}

// Stops the background indexer. Call without holding docMutex: the indexer may be waiting for it.
void stopIndexer(lpr_canvas* c) {
    if (c->cancel) lp_cancel_fire(c->cancel);
    ++c->indexGen;
    c->indexing = false;
    if (c->indexer.joinable()) c->indexer.join();
}

// Virtual size of this process in bytes (0 when unknown). On 32-bit devices the address space is a
// hard limit: background indexing stops before the rest of the process runs out of room.
int64_t processVirtualBytes() {
#if defined(__linux__)
    FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f) return 0;
    long long pages = 0;
    const bool ok = std::fscanf(f, "%lld", &pages) == 1;
    std::fclose(f);
    const long pageSize = sysconf(_SC_PAGESIZE);
    return ok && pages > 0 && pageSize > 0 ? int64_t(pages) * int64_t(pageSize) : 0;
#else
    return 0;
#endif
}

void closeDocument(lpr_canvas* c) {
    c->scheduler->setCancel(nullptr);
    c->scheduler->setDocument(nullptr, {});
    if (c->doc) lp_document_close(c->doc);
    c->doc = nullptr;
    c->pages.reset();
    c->pageCountValue = 0;
    c->pagesIndexed = 0;
    c->loadPercent = 0;
    if (c->cancel) {
        lp_cancel_destroy(c->cancel);
        c->cancel = nullptr;
    }
}

lpr_status adopt(lpr_canvas* c, lp_document* doc) {
    stopSearch(c);
    stopIndexer(c);
    lp_document_info info;
    lp_document_info_init(&info);
    lp_document_get_info(doc, &info);
    if (info.pages_complete) {
        // The page tree is already read: every page's box is known now.
        std::vector<PageSpec> pages;
        std::vector<double> widths, heights;
        pages.reserve(size_t(std::max(0, info.page_count)));
        widths.reserve(size_t(std::max(0, info.page_count)));
        heights.reserve(size_t(std::max(0, info.page_count)));
        for (int i = 0; i < info.page_count; ++i) {
            PageSpec s = pageSpecFor(doc, i);
            widths.push_back(s.width);
            heights.push_back(s.height);
            pages.push_back(s);
        }
        {
            auto shared = std::make_shared<std::vector<PageSpec>>(std::move(pages));
            std::lock_guard<std::mutex> docLock(c->docMutex);
            closeDocument(c);
            c->doc = doc;
            c->pages = shared;
            c->pageCountValue = int(shared->size());
            c->pagesIndexed = int(shared->size());
            {
                std::lock_guard<std::mutex> lock(c->inputMutex);
                c->layout.set(std::move(widths), std::move(heights));
                c->camera.setLayout(&c->layout);
                c->camera.goToPage(0);
                if (c->camera.paged())
                    c->camera.fitPage();
                else
                    c->camera.fitWidth();
                c->fullWanted = true;  // a new document clears the panel
            }
            c->scheduler->setDocument(doc, shared);
            ++c->docGeneration;  // the compositor drops the previous document's tiles
        }
        if (c->options.wake) c->options.wake(c->options.wake_user);
        return LPR_OK;
    }

    // Phase 1: the first page is laid out and drawn at once; the rest of the page tree is read in the
    // background.
    const PageSpec first = pageSpecFor(doc, 0);
    auto firstPages = std::make_shared<std::vector<PageSpec>>(1, first);
    lp_cancel* cancel = nullptr;
    lp_cancel_create(&cancel);
    {
        std::lock_guard<std::mutex> docLock(c->docMutex);
        closeDocument(c);
        c->doc = doc;
        c->pages = firstPages;
        c->pageCountValue = std::max(1, info.page_count);
        c->pagesIndexed = 1;
        c->cancel = cancel;
        {
            std::lock_guard<std::mutex> lock(c->inputMutex);
            c->layout.set({first.width}, {first.height});
            c->camera.setLayout(&c->layout);
            c->camera.goToPage(0);
            if (c->camera.paged())
                c->camera.fitPage();
            else
                c->camera.fitWidth();
            c->fullWanted = true;  // a new document clears the panel
        }
        c->scheduler->setCancel(cancel);
        c->scheduler->setDocument(doc, firstPages);
        ++c->docGeneration;  // the compositor drops the previous document's tiles
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);

    // Phase 2: read every page box and publish the full layout. The page tree is walked lazily, one
    // page at a time: the engine holds its document lock only for each step, so page 0 renders meanwhile.
    const uint64_t gen = ++c->indexGen;
    const int declared = std::max(1, info.page_count);
    c->indexing = true;
    c->indexer = std::thread([c, doc, gen, declared, first] {
        try {
            std::vector<PageSpec> pages;
            std::vector<double> widths, heights;
            const size_t initial = std::min<size_t>(size_t(declared), 4096);
            pages.reserve(initial);
            widths.reserve(initial);
            heights.reserve(initial);
            pages.push_back(first);
            widths.push_back(first.width);
            heights.push_back(first.height);
            bool stopped = false;
            for (int i = 1; i < declared; ++i) {
                if (c->indexGen.load() != gen) return;
                if ((i & 255) == 0 && sizeof(void*) == 4) {
                    const int64_t vm = processVirtualBytes();
                    if (vm > (int64_t(2) << 30) + (int64_t(700) << 20)) {  // leave room in a 32-bit address space
                        stopped = true;
                        break;
                    }
                }
                PageSpec s{};
                lp_page_box_init(&s.box);
                const lp_status boxStatus = lp_document_page_box(doc, i, &s.box);
                if (boxStatus == LP_OK) {
                    const double w = std::abs(s.box.x1 - s.box.x0), h = std::abs(s.box.y1 - s.box.y0);
                    const bool turned = s.box.rotate == 90 || s.box.rotate == 270;
                    s.width = std::max(1.0, turned ? h : w);
                    s.height = std::max(1.0, turned ? w : h);
                } else if (boxStatus == LP_ERR_MEMORY || boxStatus == LP_ERR_ARGUMENT) {
                    // Out of memory reading the page tree, or the tree turned out shorter than the file
                    // declared: keep the pages read so far.
                    stopped = true;
                    break;
                } else {
                    s.box.x0 = 0, s.box.y0 = 0, s.box.x1 = 612, s.box.y1 = 792;
                    s.width = 612, s.height = 792;
                }
                try {
                    widths.push_back(s.width);
                    heights.push_back(s.height);
                    pages.push_back(s);
                } catch (...) {
                    // Out of memory: keep the pages read so far.
                    widths.resize(pages.size());
                    heights.resize(pages.size());
                    stopped = true;
                    break;
                }
                c->pagesIndexed.store(i + 1);
            }
            int n = int(pages.size());
            if (!stopped) {
                lp_document_info full;
                lp_document_info_init(&full);
                lp_document_get_info(doc, &full);
                const int found = std::max(0, full.page_count);
                if (full.pages_complete && found < n) {  // the file declared more pages than it has
                    n = found;
                    pages.resize(size_t(n));
                    widths.resize(size_t(n));
                    heights.resize(size_t(n));
                }
            }
            {
                std::lock_guard<std::mutex> docLock(c->docMutex);
                if (c->indexGen.load() != gen) return;
                {
                    std::lock_guard<std::mutex> lock(c->inputMutex);
                    // The camera stays where it is: page 0 keeps its box. If laying out every page read
                    // does not fit in memory, fewer pages are kept.
                    for (;;) {
                        try {
                            c->layout.set(std::vector<double>(widths.begin(), widths.begin() + n),
                                          std::vector<double>(heights.begin(), heights.begin() + n));
                            break;
                        } catch (...) {
                            if (n <= 1) throw;
                            n = std::max(1, n / 2);
                            pages.resize(size_t(n));
                            widths.resize(size_t(n));
                            heights.resize(size_t(n));
                            try {
                                pages.shrink_to_fit();
                                widths.shrink_to_fit();
                                heights.shrink_to_fit();
                            } catch (...) {
                            }
                        }
                    }
                }
                auto shared = std::make_shared<std::vector<PageSpec>>(std::move(pages));
                c->pages = shared;
                c->pageCountValue = n;
                c->pagesIndexed.store(n);
                c->lastWanted.clear();  // the scheduler dropped its queue: ask for the tiles again
                c->scheduler->setDocument(doc, shared, /*keep_tiles=*/true);
                c->indexing = false;
            }
            if (c->options.wake) c->options.wake(c->options.wake_user);
        } catch (...) {
            // The engine may fail to read a huge page tree (out of memory): the first page and the pages
            // read so far stay usable.
            c->indexing = false;
            if (c->options.wake) c->options.wake(c->options.wake_user);
        }
    });
    return LPR_OK;
}

int baseLevel(const lpr_canvas* c) {
    // A whole-page fallback about 256 pixels wide (one tile), kept for every visible page.
    const double w = std::max(1.0, c->layout.width() - 2 * Layout::kGap);
    return std::clamp(int(std::floor(2 * std::log2(256.0 / w))), kMinLevel, kMaxLevel);
}

// p95 of the recent frame times, without allocating.
float frameP95Ms(const lpr_canvas* c) {
    const int n = std::min(c->statsCount, kStatsWindow);
    if (n <= 0) return 0;
    std::array<float, kStatsWindow> v{};
    std::copy_n(c->frameMs.begin(), n, v.begin());
    const int i = std::min(n - 1, int(0.95 * double(n)));
    std::nth_element(v.begin(), v.begin() + i, v.begin() + n);
    return v[size_t(i)];
}

// Upload time per frame: more while frames have headroom, less when they run long; e-paper keeps the
// base budget unless settling has been slow.
double uploadBudgetMs(const lpr_canvas* c, bool epaper) {
    if (epaper) return c->settleMsLast > 400.f ? kUploadBudgetTightMs : kUploadBudgetBaseMs;
    const float p95 = frameP95Ms(c);
    if (p95 > 14.f) return kUploadBudgetTightMs;
    if (p95 < 12.f && c->scheduler->queued() > 8) return kUploadBudgetHeadroomMs;
    return kUploadBudgetBaseMs;
}

// Uploads finished tiles within the budget; returns how many.
size_t uploadTiles(lpr_canvas* c, double budgetMs) {
    const auto start = std::chrono::steady_clock::now();
    c->uploads.clear();
    while (msSince(start) < budgetMs) {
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
        it->second = {tex, int64_t(t.width - 2) * (t.height - 2) * 4, c->frame};  // the texture drops the bleed
        c->gpuBytes += it->second.bytes;
    }
    c->uploadMsLast = float(msSince(start));
    return c->uploads.size();
}

void evict(lpr_canvas* c) {
    const int64_t budget = c->options.cache_bytes;
    // The provisional layer (the last complete presentation) stays while the current level has no tile
    // covering the same page area.
    auto provisional = [&](const TileKey& k) {
        if (c->lastPresentedLevel < 0 || k.level != c->lastPresentedLevel) return false;
        return c->gpu.find(TileKey{k.page, c->level, k.tx, k.ty}) == c->gpu.end();
    };
    while (c->gpuBytes > budget) {
        auto victim = c->gpu.end();
        for (auto it = c->gpu.begin(); it != c->gpu.end(); ++it)
            if (it->second.lastFrame < c->frame && !provisional(it->first) &&
                (victim == c->gpu.end() || it->second.lastFrame < victim->second.lastFrame))
                victim = it;
        if (victim == c->gpu.end()) break;  // everything is on screen
        if (c->backend) c->backend->destroyTexture(victim->second.texture);
        c->gpuBytes -= victim->second.bytes;
        c->gpu.erase(victim);
    }
}

// frameMs < 0: nothing was presented (uploads only); the frame times are left alone.
void publishStats(lpr_canvas* c, float frameMs) {
    if (frameMs >= 0) {
        c->frameMs[size_t(c->statsCount % kStatsWindow)] = frameMs;
        ++c->statsCount;
    }
    const int nf = std::min(c->statsCount, kStatsWindow), ni = std::min(c->intervalCount, kStatsWindow);
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    s.frame_ms_last = frameMs >= 0 ? frameMs : c->published.frame_ms_last;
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
    s.presents = c->presents;
    s.full_refreshes = c->fullRefreshes;
    s.settle_ms_last = c->settleMsLast;
    s.pages_indexed = c->pagesIndexed.load();
    s.load_percent = c->loadPercent.load(std::memory_order_relaxed);
    s.tiles_from_disk = c->scheduler->tilesFromDisk();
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

// Runs a camera command on the UI thread, then asks for a frame and reports a page change.
template <typename F>
void command(lpr_canvas* c, F&& f) {
    int before, after;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        before = c->camera.page();
        f(c->camera);
        after = c->camera.page();
        if (after != before) c->lastDirection = after > before ? 1 : -1;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (after != before && c->options.event) c->options.event(c->options.event_user, LPR_EVENT_PAGE, after);
}

}  // namespace

extern "C" {

void lpr_canvas_options_init(lpr_canvas_options* o) {
    if (!o) return;
    std::memset(o, 0, sizeof *o);
    o->size = sizeof *o;
}

void lpr_canvas_display_init(lpr_canvas_display* d) {
    if (!d) return;
    std::memset(d, 0, sizeof *d);
    d->size = sizeof *d;
    d->full_refresh_every = 8;
    d->saturation = 1;
}

void lpr_canvas_set_display(lpr_canvas* c, const lpr_canvas_display* d) {
    // The struct grows at the end: a shell built against an older header is still accepted, its new
    // fields at 0 (invert off).
    if (!c || !d || d->size < offsetof(lpr_canvas_display, invert)) return;
    lpr_canvas_display nd;
    std::memset(&nd, 0, sizeof nd);
    std::memcpy(&nd, d, std::min<size_t>(d->size, sizeof nd));
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        const bool wasEpaper = c->display.epaper != 0;
        c->display = nd;
        c->display.size = sizeof nd;
        c->display.text_darkness = std::clamp(nd.text_darkness, 0.f, 3.f);
        c->display.saturation = std::clamp(nd.saturation > 0 ? nd.saturation : 1.f, 0.f, 3.f);
        c->display.full_refresh_every = std::max(0, nd.full_refresh_every);
        c->display.invert = nd.invert != 0 ? 1 : 0;
        // E-paper: no motion. Every update must be final content, so no fling and no zoom animation.
        c->camera.flingEnabled = !nd.epaper;
        c->camera.zoomDuration = nd.epaper ? 0 : 0.22;
        // E-paper opens the menu with a centre tap by itself; elsewhere the shell asks for it and a display
        // change keeps that request.
        c->camera.tapMenu = nd.epaper != 0 || c->tapMenuWanted;
        c->refreshWanted = true;
        if (wasEpaper != (nd.epaper != 0)) c->fullWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_refresh(lpr_canvas* c, int full) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        c->refreshWanted = true;
        if (full) c->fullWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_trim(lpr_canvas* c, int level) {
    if (!c || level <= 0) return;
    std::vector<TileKey> tiles;
    std::unordered_set<int> pages;
    {
        std::lock_guard<std::mutex> lock(c->shownMutex);
        tiles = c->shownTiles;
        pages = c->shownPages;
    }
    c->scheduler->trim(tiles, pages);
    lp_context_trim(lpr_core_engine(c->core), level >= 2 ? 0 : kTrimEngineBytes);
    c->gpuTrimWanted = true;
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_set_paged(lpr_canvas* c, int paged) {
    if (!c) return;
    command(c, [&](Camera& cam) {
        // Spread only applies to paged; the layout takes its shape before the camera switches.
        const bool on = c->spreadWanted && paged != 0;
        if (c->layout.spread() != on) c->layout.setSpread(on);
        cam.setSpread(on);
        cam.setPaged(paged != 0);
    });
}

void lpr_canvas_set_tap_turns(lpr_canvas* c, int on) {
    if (!c) return;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    c->camera.tapTurns = on != 0;
}

void lpr_canvas_set_tap_menu(lpr_canvas* c, int on) {
    if (!c) return;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    c->tapMenuWanted = on != 0;
    c->camera.tapMenu = c->tapMenuWanted || c->display.epaper != 0;
}

void lpr_canvas_set_spread(lpr_canvas* c, int on) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        c->spreadWanted = on != 0;
        const bool effective = c->spreadWanted && c->camera.paged();
        if (c->layout.spread() != effective) c->layout.setSpread(effective);
        c->camera.setSpread(effective);
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_turn(lpr_canvas* c, int delta) {
    if (c) command(c, [&](Camera& cam) { cam.turn(delta); });
}

void lpr_canvas_go_to_page(lpr_canvas* c, int page) {
    if (c) command(c, [&](Camera& cam) { cam.goToPage(page); });
}

void lpr_canvas_zoom_by(lpr_canvas* c, float factor) {
    if (!c || !(factor > 0)) return;
    command(c, [&](Camera& cam) { cam.zoomAround(factor, cam.viewWidth() / 2.0, cam.viewHeight() / 2.0); });
}

void lpr_canvas_fit(lpr_canvas* c) {
    if (c) command(c, [&](Camera& cam) { cam.paged() ? cam.fitPage() : cam.fitWidth(); });
}

int lpr_canvas_current_page(lpr_canvas* c) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    return c->camera.page();
}

void lpr_canvas_go_to(lpr_canvas* c, int page, float y) {
    if (c) command(c, [&](Camera& cam) { cam.goToPoint(page, y); });
}

namespace {

// Where a destination's view starts below the top of the page, 0..1 of its displayed height.
float targetY(const lp_page_box& b, const lp_action& a) {
    const double w = std::abs(b.x1 - b.x0), h = std::abs(b.y1 - b.y0);
    double from = NAN, size = h;
    switch (b.rotate) {
        case 90: from = a.left - std::min(b.x0, b.x1), size = w; break;
        case 180: from = a.top - std::min(b.y0, b.y1); break;
        case 270: from = std::max(b.x0, b.x1) - a.left, size = w; break;
        default: from = std::max(b.y0, b.y1) - a.top; break;
    }
    if (!std::isfinite(from) || !(size > 0)) return 0;
    return float(std::clamp(from / size, 0.0, 1.0));
}

}  // namespace

lpr_status lpr_canvas_fingerprint(lpr_canvas* c, char out[65]) {
    if (!c || !out) return LPR_ERR_ARGUMENT;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc) return LPR_ERR_ARGUMENT;
    out[0] = 0;
    const lp_status s = lp_document_fingerprint(c->doc, out);
    return s == LP_OK ? LPR_OK : LPR_ERR_INTERNAL;
}

lpr_status lpr_canvas_view_pos(lpr_canvas* c, int* page, float* x, float* y, float* zoom) {
    if (!c) return LPR_ERR_ARGUMENT;
    std::lock_guard<std::mutex> docLock(c->docMutex);
    if (!c->doc) return LPR_ERR_ARGUMENT;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    if (page) *page = c->camera.page();
    if (x) *x = float(c->camera.x());
    if (y) *y = float(c->camera.y());
    if (zoom) *zoom = float(c->camera.zoom());
    return LPR_OK;
}

lpr_status lpr_canvas_set_pos(lpr_canvas* c, int page, float x, float y, float zoom) {
    if (!c) return LPR_ERR_ARGUMENT;
    {
        std::lock_guard<std::mutex> docLock(c->docMutex);
        if (!c->doc) return LPR_ERR_ARGUMENT;
        std::lock_guard<std::mutex> lock(c->inputMutex);
        // Paged: the page (or its slot) first, then the exact point and zoom inside it; continuous: the
        // document point and zoom.
        if (c->camera.paged()) c->camera.goToPage(page);
        c->camera.set(double(x), double(y), zoom > 0.f ? double(zoom) : c->camera.zoom());
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    return LPR_OK;
}

size_t lpr_canvas_page_label(lpr_canvas* c, int index, char* buf, size_t cap) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc || index < 0) return 0;
    return lp_document_page_label(c->doc, index, buf, cap);
}

lpr_status lpr_canvas_page_thumbnail(lpr_canvas* c, int page, int maxWidth, int* w, int* h, uint32_t* rgba) {
    if (!c || !w || !h || maxWidth <= 0) return LPR_ERR_ARGUMENT;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc || !c->pages || page < 0 || page >= int(c->pages->size())) return LPR_ERR_ARGUMENT;
    const PageSpec& spec = (*c->pages)[size_t(page)];
    const int width = std::clamp(maxWidth, 8, 2048);
    const int height = std::max(1, lp_fit_height(&spec.box, width));
    *w = width;
    *h = height;
    if (!rgba) return LPR_OK;
    lp_load_options lo;
    lp_load_options_init(&lo);
    lo.text = 0;
    lp_page* p = nullptr;
    if (lp_page_load(c->doc, page, &lo, &p) != LP_OK || !p) return LPR_ERR_INTERNAL;
    lp_render_params rp;
    lp_render_params_init(&rp);
    lp_fit_matrix(&spec.box, width, 1.0, rp.matrix);
    rp.background = 0xFFFFFFFFu;
    rp.threads = 1;
    lp_bitmap bm{rgba, width, height, size_t(width) * 4, LP_PIXEL_NATIVE};
    const lp_status s = lp_page_render(p, &rp, &bm);
    lp_page_close(p);
    return s == LP_OK ? LPR_OK : LPR_ERR_INTERNAL;
}

void lpr_search_options_init(lpr_search_options* o) {
    if (!o) return;
    std::memset(o, 0, sizeof *o);
    o->size = sizeof *o;
}

namespace {

lp_search_options toEngineOptions(const lpr_search_options* o) {
    lp_search_options so;
    lp_search_options_init(&so);
    if (o && o->size >= sizeof(lpr_search_options)) {
        so.match_case = o->match_case;
        so.match_diacritics = o->match_diacritics;
        so.whole_word = o->whole_word;
    }
    return so;
}

struct SearchCallbackCtx {
    lpr_search_callback callback;
    void* user;
};

int searchCallback(void* u, int page, int matchIndex, int matchCount, const char* snippet, int offset, int length) {
    auto* ctx = static_cast<SearchCallbackCtx*>(u);
    const std::string copy(snippet ? snippet : "");  // the engine's string lives for this call only
    return ctx->callback(ctx->user, page, matchIndex, matchCount, copy.c_str(), offset, length);
}

}  // namespace

lpr_status lpr_canvas_search(lpr_canvas* c, const char* query, const lpr_search_options* options, int first,
                             int last, lpr_search_callback callback, void* user, lp_cancel* cancel) {
    if (!c || !query || !callback) return LPR_ERR_ARGUMENT;
    stopSearch(c);
    if (cancel) lp_cancel_reset(cancel);  // a previous search may have fired the same token
    lp_document* doc = nullptr;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        doc = c->doc;
    }
    if (!doc) return LPR_ERR_ARGUMENT;
    const lp_search_options so = toEngineOptions(options);
    const std::string q(query);
    SearchCallbackCtx ctx{callback, user};
    {
        std::lock_guard<std::mutex> lock(c->searchMutex);
        c->searchToken = cancel;
        c->searchThread = std::thread([doc, q, so, first, last, ctx, cancel]() mutable {
            lp_document_search_snippets(doc, q.c_str(), &so, first, last, 60, searchCallback, &ctx, cancel);
        });
    }
    return LPR_OK;
}

int lpr_canvas_match_quads(lpr_canvas* c, int page, const char* query, const lpr_search_options* options,
                           int matchIndex, float* quads, int cap) {
    if (!c || !query || !*query || matchIndex < 0 || cap < 0 || (cap > 0 && !quads)) return 0;
    std::lock_guard<std::mutex> docLock(c->docMutex);
    if (!c->doc || !c->pages || page < 0 || page >= int(c->pages->size())) return 0;
    const PageSpec& spec = (*c->pages)[size_t(page)];
    lp_load_options lo;
    lp_load_options_init(&lo);
    lo.text = 1;  // search needs the page's text
    lp_page* p = nullptr;
    if (lp_page_load(c->doc, page, &lo, &p) != LP_OK || !p) return 0;
    int written = 0;
    lp_text* text = nullptr;
    if (lp_page_text(p, &text) == LP_OK && text) {
        const lp_search_options so = toEngineOptions(options);
        int mi = 0, mc = 0;
        if (lp_text_find(text, query, &so, matchIndex, &mi, &mc) && mc > 0) {
            lp_quad q[64];
            const int total = lp_text_selection(text, mi, mc, q, 64);
            double m[6];
            lp_fit_matrix(&spec.box, 1024, 1.0, m);
            const int H = std::max(1, lp_fit_height(&spec.box, 1024));
            for (int k = 0; k < total && k < cap; ++k) {
                const double xs[4] = {q[k].x0, q[k].x1, q[k].x2, q[k].x3};
                const double ys[4] = {q[k].y0, q[k].y1, q[k].y2, q[k].y3};
                for (int j = 0; j < 4; ++j) {
                    const double nx = (m[0] * xs[j] + m[2] * ys[j] + m[4]) / 1024.0;
                    const double ny = (m[1] * xs[j] + m[3] * ys[j] + m[5]) / double(H);
                    quads[4 * k + 2 * j] = float(nx);
                    quads[4 * k + 2 * j + 1] = float(ny);
                }
            }
            written = std::min(total, cap);
        }
        lp_text_close(text);
    }
    lp_page_close(p);
    return written;
}

void lpr_canvas_set_highlight(lpr_canvas* c, int page, const float* quads, int count) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->highlightMutex);
        c->highlightQuads.clear();
        c->highlightPage = count > 0 && quads ? page : -1;
        if (count > 0 && quads) c->highlightQuads.assign(quads, quads + size_t(count) * 8);
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

lpr_status lpr_canvas_outline(lpr_canvas* c, lpr_outline** out) {
    if (!c || !out) return LPR_ERR_ARGUMENT;
    *out = nullptr;
    auto* o = new (std::nothrow) lpr_outline;
    if (!o) return LPR_ERR_MEMORY;
    std::lock_guard<std::mutex> lock(c->docMutex);
    o->generation = c->docGeneration;
    lp_outline* src = nullptr;
    // Resolving destinations walks the whole page tree: skip while it is not complete yet.
    lp_document_info info;
    lp_document_info_init(&info);
    const bool pagesComplete = c->doc && lp_document_get_info(c->doc, &info) == LP_OK && info.pages_complete;
    if (pagesComplete && lp_document_outline(c->doc, &src) == LP_OK && src) {
        const int n = lp_outline_count(src);
        o->items.reserve(size_t(std::max(0, n)));
        for (int i = 0; i < n; ++i) {
            lp_outline_item it;
            lp_outline_item_init(&it);
            lp_action a;
            lp_action_init(&a);
            lpr_outline::Item item;
            if (lp_outline_get(src, i, &it) == LP_OK) {
                item.title = it.title ? it.title : "";
                item.depth = it.depth, item.parent = it.parent, item.childCount = it.child_count, item.open = it.open;
            }
            if (lp_outline_action(src, i, &a) == LP_OK && a.kind == LP_ACTION_GOTO) {
                if (a.page < 0 && a.name) lp_document_find_dest(c->doc, a.name, &a);  // a named destination
                if (c->pages && a.page >= 0 && a.page < int(c->pages->size())) {
                    item.page = a.page;
                    item.y = targetY((*c->pages)[size_t(a.page)].box, a);
                    char buf[64];
                    const size_t len = lp_document_page_label(c->doc, a.page, buf, sizeof buf);
                    item.label = len > 0 ? std::string(buf) : std::to_string(a.page + 1);
                }
            }
            o->items.push_back(std::move(item));
        }
        lp_outline_close(src);
    }
    *out = o;
    return LPR_OK;
}

void lpr_outline_close(lpr_outline* o) {
    delete o;
}

int lpr_outline_count(const lpr_outline* o) {
    return o ? int(o->items.size()) : 0;
}

void lpr_outline_item_init(lpr_outline_item* item) {
    if (!item) return;
    std::memset(item, 0, sizeof *item);
    item->size = sizeof *item;
    item->title = item->label = "";
    item->parent = item->page = -1;
}

lpr_status lpr_outline_get(const lpr_outline* o, int index, lpr_outline_item* out) {
    if (!o || !out || out->size < sizeof(lpr_outline_item) || index < 0 || index >= int(o->items.size()))
        return LPR_ERR_ARGUMENT;
    const auto& it = o->items[size_t(index)];
    out->title = it.title.c_str();
    out->label = it.label.c_str();
    out->depth = it.depth, out->parent = it.parent, out->child_count = it.childCount, out->open = it.open;
    out->page = it.page;
    out->y = it.y;
    return LPR_OK;
}

int lpr_canvas_outline_current(lpr_canvas* c, const lpr_outline* o) {
    if (!c || !o) return -1;
    std::lock_guard<std::mutex> docLock(c->docMutex);
    if (o->generation != c->docGeneration) return -1;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    const Layout& layout = c->layout;
    if (layout.count() == 0) return -1;
    const Rect v = c->camera.visible();
    double point = v.y + 0.25 * v.h;
    if (c->camera.paged()) {
        const Rect p = layout.slotRect(std::clamp(c->camera.page(), 0, layout.count() - 1));
        point = std::min(v.y + v.h, p.y + p.h) - 1e-3;  // all of the page (or pair) on screen counts as read
    }
    int best = -1;
    double bestAt = -1;
    for (int i = 0; i < int(o->items.size()); ++i) {
        const auto& it = o->items[size_t(i)];
        if (it.page < 0 || it.page >= layout.count()) continue;
        const Rect& p = layout.page(it.page);
        const double at = p.y + double(it.y) * p.h;
        if (at <= point && at >= bestAt) best = i, bestAt = at;
    }
    return best;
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
    if (c->options.threads <= 0) {
        // cores - 2, but at least 3 when there are 4+ cores: a 4-core phone (SHIELD) gets 3 workers, which
        // the tile phase uses well, while desktop keeps cores - 2. Workers run below normal priority.
        const int cores = int(std::thread::hardware_concurrency());
        c->options.threads = std::max(1, std::max(cores - 2, std::min(3, cores - 1)));
    }
    if (c->options.tile_size <= 0) c->options.tile_size = 512;
    if (c->options.cache_bytes <= 0) c->options.cache_bytes = int64_t(192) << 20;
    if (c->options.page_cache_bytes <= 0) c->options.page_cache_bytes = int64_t(64) << 20;
    if (!(c->options.density > 0)) c->options.density = 1;
    lpr_canvas_display_init(&c->display);
    auto wake = c->options.wake;
    void* user = c->options.wake_user;
    c->scheduler = std::make_unique<Scheduler>(
        c->options.threads, c->options.tile_size,
        [wake, user] {
            if (wake) wake(user);
        },
        c->options.disk_cache_dir ? c->options.disk_cache_dir : "", c->options.disk_cache_limit,
        double(c->options.density));
    c->scheduler->setPageCacheBudget(c->options.page_cache_bytes);
    c->scheduler->setProgress([c](int64_t done, int64_t total) {
        if (total <= 0) return;
        const int64_t pct = std::clamp<int64_t>(done * 100 / total, 0, 100);
        c->loadPercent.store(int(pct), std::memory_order_relaxed);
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
    stopSearch(c);
    stopIndexer(c);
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
    return c ? c->pageCountValue.load() : 0;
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
    Camera::Action action = Camera::Action::None;
    int before, after;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        before = c->camera.page();
        action = c->camera.touch(p, seconds(timeNs), cancelled != 0);
        after = c->camera.page();
        if (after != before) c->lastDirection = after > before ? 1 : -1;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (!c->options.event) return;
    if (after != before) c->options.event(c->options.event_user, LPR_EVENT_PAGE, after);
    if (action == Camera::Action::Menu) c->options.event(c->options.event_user, LPR_EVENT_MENU, 0);
}

unsigned lpr_canvas_draw(lpr_canvas* c, int64_t frameTimeNs) {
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
        c->presentedAny = c->presentedFast = c->presentedComplete = c->timedOut = false;
        c->lastPresentedLevel = -1;
        c->settleStartNs = c->flashUntilNs = 0;
        c->qualitySinceFull = c->presents = c->fullRefreshes = 0;
    }
    ++c->frame;
    Camera cam;
    lpr_canvas_display display;
    bool animating, touching, refresh, full;
    int readingDirection;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        animating = c->camera.advance(seconds(frameTimeNs));
        touching = c->camera.touching();
        cam = c->camera;
        display = c->display;
        refresh = c->refreshWanted;
        full = c->fullWanted;
        readingDirection = c->lastDirection;
    }
    int highlightOnPage = -1;
    std::vector<float> highlight;
    {
        std::lock_guard<std::mutex> lock(c->highlightMutex);
        highlightOnPage = c->highlightPage;
        if (highlightOnPage >= 0) highlight = c->highlightQuads;
    }
    const bool epaper = display.epaper != 0;
    const bool invert = !epaper && display.invert != 0;  // night mode; e-paper ignores it
    const bool still = !animating && !touching;
    size_t uploaded = uploadTiles(c, uploadBudgetMs(c, epaper));

    const int T = c->options.tile_size;
    const Rect view = cam.visible();
    const double z = cam.zoom();
    const int target = levelFor(z);
    const int base = std::min(baseLevel(c), target);
    c->zoom = z;
    c->level = target;
    int first = 0, last = -1;
    if (cam.paged() && c->layout.count() > 0) {
        // Only the slot read (one page, or the pair in spread), even where the screen shows past its edges.
        c->layout.slotRange(c->layout.slotOf(cam.page()), &first, &last);
    } else {
        c->layout.pagesIn(view.y, view.bottom(), &first, &last);
    }
    c->firstVisible = cam.page();

    auto toScreen = [&](const Rect& r, int* x, int* y, int* w, int* h) {
        const double x0 = std::round((r.x - view.x) * z), y0 = std::round((r.y - view.y) * z);
        const double x1 = std::round((r.right() - view.x) * z), y1 = std::round((r.bottom() - view.y) * z);
        *x = int(x0), *y = int(y0), *w = int(x1 - x0), *h = int(y1 - y0);
    };

    std::vector<TileKey> wanted;
    std::vector<std::pair<double, TileKey>> sharp;
    // No tile of this document has finished yet: ask for the cheapest tile first. On a heavy CAD page
    // (GECE) the centre tile costs ~2 s and the corner ones under a millisecond, so the first content
    // appears from the corner of the viewport instead of after the most expensive tile. Once a tile is
    // rendered, the usual centre-first order resumes.
    const bool firstFrame = c->scheduler->rendered() == 0;
    const double cxDoc = view.x + view.w / 2, cyDoc = view.y + view.h / 2;
    const double oxDoc = firstFrame ? view.x : cxDoc, oyDoc = firstFrame ? view.y : cyDoc;
    auto addTiles = [&](int page, int lvl, const Rect& area, std::vector<std::pair<double, TileKey>>& outv) {
        const Rect& pr = c->layout.page(page);
        const PageGrid g = pageGrid((*c->pages)[size_t(page)].box, pr.w, pr.h, lvl, T);
        const int tx0 = std::max(0, int(std::floor((area.x - pr.x) * g.scaleX / T)));
        const int ty0 = std::max(0, int(std::floor((area.y - pr.y) * g.scaleY / T)));
        const int tx1 = std::min(g.columns - 1, int(std::floor((area.right() - pr.x) * g.scaleX / T)));
        const int ty1 = std::min(g.rows - 1, int(std::floor((area.bottom() - pr.y) * g.scaleY / T)));
        for (int ty = ty0; ty <= ty1; ++ty)
            for (int tx = tx0; tx <= tx1; ++tx) {
                const Rect r = tileRect(pr, g, tx, ty, T);
                const double d = std::hypot(r.x + r.w / 2 - oxDoc, r.y + r.h / 2 - oyDoc);
                outv.push_back({d, TileKey{page, lvl, tx, ty}});
            }
    };
    // Sharp tiles on screen, nearest the centre (or the viewport corner on the first frame) first.
    // The screen is complete when all are on the GPU.
    for (int i = first; i <= last; ++i) addTiles(i, target, view, sharp);
    std::sort(sharp.begin(), sharp.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    auto allSharp = [&] {
        for (auto& [d, k] : sharp)
            if (!c->gpu.count(k)) return false;
        return true;
    };
    bool complete = allSharp();
    if (epaper && still && !complete) {
        // E-paper at rest, page not final yet: nothing moves, so upload more, but only until the screen is
        // complete and within a bounded time (workers keep finishing prefetch tiles meanwhile).
        const auto waitStart = std::chrono::steady_clock::now();
        while (!complete && msSince(waitStart) < kWaitUploadBudgetMs) {
            const size_t n = uploadTiles(c, uploadBudgetMs(c, epaper));
            if (n == 0) break;
            uploaded += n;
            complete = allSharp();
        }
    }

    // Should this frame reach the screen, and how?
    const ViewKey key{view.x, view.y, z, cam.viewWidth(), cam.viewHeight(), cam.page(), cam.paged()};
    const bool changed = !c->presentedAny || !(key == c->presented);
    bool present = true, again = false;
    lpr_update update = LPR_UPDATE_NORMAL;
    bool flash = false;
    if (epaper && (!c->pages || c->pages->empty())) {
        present = false;  // no document yet: keep the screen as it is (no flash for nothing)
    } else if (epaper && c->flashUntilNs) {
        // The black frame of a flash is on screen: the page follows once the panel has shown it.
        present = false;
        if (frameTimeNs >= c->flashUntilNs || !still) {
            c->flashUntilNs = 0;
            present = true;
            update = LPR_UPDATE_QUALITY;
        } else {
            again = true;
        }
    } else if (epaper) {
        present = false;
        if (!still) {
            // Fingers move: a light preview with whatever is ready, a few times a second.
            c->settleStartNs = 0;
            if (changed || uploaded > 0) {
                const int64_t interval = display.preview_interval_ms > 0
                                             ? int64_t(display.preview_interval_ms) * 1'000'000
                                             : kPreviewIntervalNs;
                if (frameTimeNs - c->lastPresentNs >= interval) {
                    present = true;
                    update = LPR_UPDATE_FAST;
                } else {
                    again = true;
                }
            }
        } else if (changed || refresh || c->presentedFast || !c->presentedComplete) {
            // At rest: the final frame once every visible tile is sharp, or what is ready after a timeout.
            // After a timeout the screen waits for the missing tiles alone (no new timeout, no flashing).
            if (!c->settleStartNs) c->settleStartNs = frameTimeNs;
            const bool late = frameTimeNs - c->settleStartNs >= kSettleTimeoutNs;
            const bool onlyMissing = !changed && !refresh && !c->presentedFast && c->timedOut;
            if (complete || (late && !onlyMissing)) {
                present = true;
                c->timedOut = !complete;
                const int every = display.full_refresh_every;
                if (full || (every > 0 && c->qualitySinceFull + 1 >= every)) {
                    update = LPR_UPDATE_FULL;
                    c->qualitySinceFull = 0;
                    ++c->fullRefreshes;
                    if (display.full_refresh_flash) {
                        flash = true;
                        c->flashUntilNs = frameTimeNs + kFlashNs;
                        again = true;
                    }
                } else {
                    update = LPR_UPDATE_QUALITY;
                    ++c->qualitySinceFull;
                }
                c->settleMsLast = float(double(frameTimeNs - c->settleStartNs) / 1e6);
                c->settleStartNs = 0;
            } else if (!onlyMissing) {
                again = true;  // poll for the timeout; finished tiles also wake the shell
            }
        }
    }
    if (present) {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        c->refreshWanted = false;
        if (update == LPR_UPDATE_FULL || !epaper) c->fullWanted = false;
    }

    double waitMs = 0;
    if (flash) {
        // One black frame; the page comes in a later frame. The screen is not up to date yet.
        if (c->backend) {
            const auto beginStart = std::chrono::steady_clock::now();
            c->backend->begin(cam.viewWidth(), cam.viewHeight(), kFlash);
            waitMs = msSince(beginStart);
            c->backend->end();
        }
        c->presentedAny = false;
        c->lastPresentNs = frameTimeNs;
        ++c->presents;
        publishStats(c, float(std::max(0.0, msSince(start) - waitMs)));
        return LPR_DRAW_AGAIN | LPR_DRAW_PRESENT | (unsigned(LPR_UPDATE_FULL) << 2);
    }
    if (present && c->backend) {
        // The first GL call of a frame may wait for a free buffer (vsync back-pressure): not counted as work.
        const auto beginStart = std::chrono::steady_clock::now();
        c->backend->begin(cam.viewWidth(), cam.viewHeight(),
                          epaper ? kEpaperBackground : (invert ? kNightBackground : kBackground));
        waitMs = msSince(beginStart);
        c->backend->setTone(1.f + kDarknessGamma * display.text_darkness, display.saturation);
        c->backend->setInvert(invert ? 1 : 0);
    }
    std::vector<std::pair<TileKey, uint32_t>> drawList;
    for (int i = first; i <= last; ++i) {
        const Rect& pr = c->layout.page(i);
        int x, y, w, h;
        toScreen(pr, &x, &y, &w, &h);
        // Provisional layer: if the last complete presentation covers the visible part of the page, its
        // tiles stand in for the white paper until the new level is ready (no white flash on zoom).
        bool provisionalCover = false;
        if (c->lastPresentedLevel >= 0 && c->lastPresentedLevel != target) {
            const double vx0 = std::max(pr.x, view.x), vx1 = std::min(pr.right(), view.right());
            const double vy0 = std::max(pr.y, view.y), vy1 = std::min(pr.bottom(), view.bottom());
            if (vx0 < vx1 && vy0 < vy1) {
                const PageGrid g = pageGrid((*c->pages)[size_t(i)].box, pr.w, pr.h, c->lastPresentedLevel, T);
                const int tx0 = std::clamp(int(std::floor((vx0 - pr.x) * g.scaleX / T)), 0, g.columns - 1);
                const int ty0 = std::clamp(int(std::floor((vy0 - pr.y) * g.scaleY / T)), 0, g.rows - 1);
                const int tx1 = std::clamp(int(std::floor((vx1 - pr.x) * g.scaleX / T)), 0, g.columns - 1);
                const int ty1 = std::clamp(int(std::floor((vy1 - pr.y) * g.scaleY / T)), 0, g.rows - 1);
                provisionalCover = true;
                for (int ty = ty0; ty <= ty1 && provisionalCover; ++ty)
                    for (int tx = tx0; tx <= tx1; ++tx)
                        if (!c->gpu.count(TileKey{i, c->lastPresentedLevel, tx, ty})) {
                            provisionalCover = false;
                            break;
                        }
            }
        }
        if (present && c->backend && !provisionalCover) c->backend->fillRect(x, y, w, h, invert ? kPaperNight : kPaper);
        // Everything cached for this page that is on screen, coarse first so that sharper tiles cover it.
        drawList.clear();
        for (auto& [k, t] : c->gpu) {
            if (k.page != i || (k.level > target + 2 && k.level != c->lastPresentedLevel)) continue;
            const PageGrid g = pageGrid((*c->pages)[size_t(i)].box, pr.w, pr.h, k.level, T);
            if (!tileRect(pr, g, k.tx, k.ty, T).intersects(view)) continue;
            t.lastFrame = c->frame;
            drawList.push_back({k, t.texture});
        }
        if (!present || !c->backend) continue;
        std::stable_sort(drawList.begin(), drawList.end(),
                         [](const auto& a, const auto& b) { return a.first.level < b.first.level; });
        for (const auto& [k, tex] : drawList) {
            const PageGrid g = pageGrid((*c->pages)[size_t(i)].box, pr.w, pr.h, k.level, T);
            toScreen(tileRect(pr, g, k.tx, k.ty, T), &x, &y, &w, &h);
            c->backend->drawTexture(tex, x, y, w, h);
        }
        if (present && c->backend && highlightOnPage == i) {
            // Search match quads, in normalised page coordinates.
            for (size_t q = 0; q + 7 < highlight.size(); q += 8) {
                double minX = highlight[q], maxX = highlight[q], minY = highlight[q + 1], maxY = highlight[q + 1];
                for (int j = 1; j < 4; ++j) {
                    const double qx = highlight[q + size_t(2 * j)], qy = highlight[q + size_t(2 * j + 1)];
                    minX = std::min(minX, qx), maxX = std::max(maxX, qx);
                    minY = std::min(minY, qy), maxY = std::max(maxY, qy);
                }
                const Rect r{pr.x + minX * pr.w, pr.y + minY * pr.h, (maxX - minX) * pr.w, (maxY - minY) * pr.h};
                toScreen(r, &x, &y, &w, &h);
                c->backend->fillRect(x, y, w, h, kHighlight);
            }
        }
    }
    if (present && c->backend) c->backend->end();
    if (present) {
        c->presented = key;
        c->presentedAny = true;
        c->presentedFast = update == LPR_UPDATE_FAST;
        c->presentedComplete = complete;
        if (complete) c->lastPresentedLevel = target;
        c->lastPresentNs = frameTimeNs;
        ++c->presents;
    }

    // Wanted tiles: fallbacks of the visible pages, sharp tiles on screen, then what comes next. On the
    // first frame the sharp tiles go first: a base tile of a heavy page covers half the page and is as
    // expensive as the whole page.
    auto addBase = [&] {
        for (int i = first; i <= last; ++i) {
            std::vector<std::pair<double, TileKey>> b;
            addTiles(i, base, c->layout.page(i), b);
            for (auto& [d, k] : b) wanted.push_back(k);
        }
    };
    if (firstFrame) {
        for (auto& [d, k] : sharp) wanted.push_back(k);
        addBase();
    } else {
        addBase();
        for (auto& [d, k] : sharp) wanted.push_back(k);
    }
    {
        std::lock_guard<std::mutex> lock(c->shownMutex);
        c->shownTiles = wanted;
        c->shownPages.clear();
        for (int i = first; i <= last; ++i) c->shownPages.insert(i);
    }
    // Direction of travel: a fling wins; otherwise the direction of the last page change; down at rest.
    const double vy = cam.velocityY();
    const int dir = vy > 0 ? 1 : (vy < 0 ? -1 : (readingDirection != 0 ? readingDirection : 1));
    c->scheduler->setPrefetchHint(dir, cam.page());
    std::vector<std::pair<double, TileKey>> pre;
    if (cam.paged() && c->layout.count() > 0) {
        // The rest of a zoomed page, then the next and previous pages, so that turns show at once.
        // A page of another size opens at its own fit, so at the level of that fit.
        const int p = cam.page();
        const int slot = c->layout.slotOf(p);
        const bool atFit = z <= cam.fitPageZoom() * 1.001;
        if (still && !atFit) {
            // A zoomed slot: the screens around this one (the next steps in reading order), not the whole
            // page, which at a deep zoom is hundreds of tiles.
            const Rect around{view.x - view.w, view.y - view.h, view.w * 3, view.h * 3};
            for (int i = first; i <= last; ++i) addTiles(i, target, around, pre);
        }
        auto prefetchPage = [&](int n) {
            if (n < 0 || n >= c->layout.count()) return;
            const Rect& nr = c->layout.page(n);
            const int level = atFit ? levelFor(std::min(cam.viewWidth() / nr.w, cam.viewHeight() / nr.h)) : target;
            addTiles(n, std::min(base, level), nr, pre);
            if (!still) return;
            if (atFit) {
                addTiles(n, level, nr, pre);
            } else {
                // Zoomed: only the screen a turn lands on (top left of the next page, bottom right of the
                // previous one), not the whole page at this zoom.
                const Rect landing = n > p ? Rect{nr.x, nr.y, view.w, view.h}
                                           : Rect{nr.right() - view.w, nr.bottom() - view.h, view.w, view.h};
                addTiles(n, level, landing, pre);
            }
        };
        auto prefetchSlot = [&](int s) {
            int f, l;
            c->layout.slotRange(s, &f, &l);
            for (int n = f; n <= l; ++n) prefetchPage(n);
        };
        // The next slot and the previous one, then the one after the next in the direction of travel.
        prefetchSlot(slot + dir);
        prefetchSlot(slot - dir);
        prefetchSlot(slot + 2 * dir);
    } else {
        // Two screens ahead in the direction of travel (down when at rest) and one behind.
        for (int offset : {dir, 2 * dir, -dir}) {
            const Rect ahead{view.x, view.y + offset * view.h, view.w, view.h};
            int pf0 = 0, pf1 = -1;
            c->layout.pagesIn(ahead.y, ahead.bottom(), &pf0, &pf1);
            for (int i = pf0; i <= pf1; ++i) {
                addTiles(i, base, c->layout.page(i), pre);
                if (!animating || offset == dir) addTiles(i, target, ahead, pre);
            }
        }
    }
    for (auto& [d, k] : pre) wanted.push_back(k);
    // Mark cached tiles on screen as used, so that eviction keeps them; prefetched ones stay older so
    // that the budget wins over prefetch. Ask only for the missing ones, once each. Prefetch is asked
    // only while its tiles fit in the cache: past the budget they would be evicted and asked again
    // every frame (with the disk cache, re-read every frame).
    std::vector<TileKey> missing;
    std::unordered_set<TileKey, TileKeyHash> seen;
    const size_t shownCount = wanted.size() - pre.size();
    const int64_t tileBytes = int64_t(T) * T * 4;  // the texture's pixels (the bleed is dropped on upload)
    int64_t needBytes = c->gpuBytes;
    for (size_t wi = 0; wi < wanted.size(); ++wi) {
        const TileKey& k = wanted[wi];
        if (!seen.insert(k).second) continue;
        auto it = c->gpu.find(k);
        if (it != c->gpu.end()) {
            if (wi < shownCount) it->second.lastFrame = c->frame;
        } else if (wi < shownCount || needBytes + tileBytes <= c->options.cache_bytes) {
            missing.push_back(k);
            needBytes += tileBytes;
        }
    }
    if (c->gpuTrimWanted.exchange(false)) {
        // Memory pressure: only the screen's tiles stay on the GPU; prefetch comes again when needed.
        const size_t shown = wanted.size() - pre.size();
        std::unordered_set<TileKey, TileKeyHash> keep(wanted.begin(), wanted.begin() + long(shown));
        for (auto it = c->gpu.begin(); it != c->gpu.end();) {
            if (keep.count(it->first)) {
                ++it;
                continue;
            }
            if (c->backend) c->backend->destroyTexture(it->second.texture);
            c->gpuBytes -= it->second.bytes;
            it = c->gpu.erase(it);
        }
        c->lastWanted.clear();
    }
    if (missing != c->lastWanted) {
        c->scheduler->submit(missing);
        c->lastWanted = missing;
    }
    evict(c);

    if (present) noteInterval(c, frameTimeNs, animating || (epaper && !still));
    publishStats(c, present ? float(std::max(0.0, msSince(start) - waitMs)) : -1.f);
    if (!epaper) again = animating;
    unsigned r = (again || c->scheduler->hasCompleted()) ? LPR_DRAW_AGAIN : 0u;
    if (present) r |= LPR_DRAW_PRESENT | (unsigned(update) << 2);
    return r;
}

lpr_update lpr_canvas_draw_update(unsigned r) {
    return static_cast<lpr_update>((r >> 2) & 3u);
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
    // Also idle when the workers wait for uploads: only the next draw can let them go on.
    while ((c->scheduler->queued() > 0 && !c->scheduler->paused()) || c->scheduler->rendering() > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

}  // namespace lpr::canvas
