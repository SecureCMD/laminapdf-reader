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
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "backend.h"
#include "camera.h"
#include "canvas_internal.h"
#include "comments.h"
#include "core_internal.h"
#include "layout.h"
#include "page_units.h"
#include "scheduler.h"
#include "search.h"
#include "tiles.h"

using namespace lpr::canvas;

namespace {

constexpr uint32_t kBackground = 0xFFE7EAEF;        // around the pages
constexpr uint32_t kEpaperBackground = 0xFFFFFFFF;  // e-paper: no grey band to flash
constexpr uint32_t kPaper = 0xFFFFFFFF;
constexpr uint32_t kHit = 0x73FFD400;         // search matches (45 % yellow)
constexpr uint32_t kCurrentHit = 0x8CFF8C00;  // the match shown (55 % orange)
constexpr uint32_t kSelection = 0x471D5BD6;   // selected text (28 % accent)
constexpr uint32_t kMarked = 0x2E1D5BD6;      // the comment being read (18 % accent), with an outline
constexpr uint32_t kMarkedEdge = 0xFF1D5BD6;
constexpr uint32_t kHandle = 0xFF1D5BD6;  // selection handles
constexpr double kKnobDp = 8;             // a handle's knob, below the line
constexpr double kHandleReachDp = 28;     // a finger this close to a knob takes the handle
constexpr double kSelectTolerance = 8;    // page units around a long press that still find text
constexpr double kLinkSlopDp =
    6;  // links answer a little outside their area                // a page whose tiles are not ready
constexpr size_t kTrimEngineBytes = size_t(16) << 20;  // decoded images kept per document under pressure
constexpr double kUploadBudgetMs = 2.5;                // at least one tile per frame is uploaded
constexpr double kWaitUploadBudgetMs = 40;             // e-paper at rest, page not final: nothing moves on screen
constexpr int kStatsWindow = 120;
constexpr int64_t kPreviewIntervalNs = 60'000'000;   // e-paper default: at most ~16 previews a second
constexpr int64_t kSettleTimeoutNs = 2'000'000'000;  // e-paper: show what is ready if tiles take longer
constexpr float kDarknessGamma = 0.45f;              // gamma added per step of text darkness
constexpr int64_t kFlashNs = 200'000'000;            // e-paper: how long the black frame of a flash stays
constexpr uint32_t kFlash = 0xFF000000;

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
    uint64_t content = 0;  // drawn with this content version; older ones are shown until replaced
};

// What a presented frame showed, to tell whether the screen is out of date.
struct ViewKey {
    double x = 0, y = 0, zoom = 0;
    int width = 0, height = 0, page = -1;
    bool paged = false;
    bool operator==(const ViewKey&) const = default;
};

}  // namespace

// The text selection: characters first..last of one page, its line rectangles as fractions of the page.
struct Selection {
    enum class Drag { None, Extend, Start, End };
    bool active = false;
    int page = -1;
    int first = 0, last = 0;
    int wordFirst = 0, wordLast = 0;  // the word the long press chose: an extending drag keeps it
    lp_text* text = nullptr;          // of that page, owned
    std::vector<Rect> rects;
    Drag drag = Drag::None;
    size_t lastCount = 0;  // pointers down at the previous touch
    double tapX = 0, tapY = 0, tapT = 0;
    bool tapMoved = false;
    double grabDx = 0, grabDy = 0;  // from the end of the line a handle was taken by to the finger
};

struct lpr_canvas {
    lpr_core* core = nullptr;
    lpr_canvas_options options{};
    lp_document* doc = nullptr;
    std::vector<PageSpec> pages;
    Layout layout;
    LayoutOptions layoutOptions;  // under docMutex
    std::unique_ptr<Scheduler> scheduler;

    // Document, pages and layout change only when a document is opened, under docMutex; the compositor holds
    // it for a whole frame. Lock order: docMutex, then inputMutex.
    mutable std::mutex docMutex;
    uint64_t docGeneration = 0, drawnGeneration = 0;

    // Camera, gestures and display settings: written on the UI thread, read on the compositor thread.
    std::mutex inputMutex;
    Camera camera;
    lpr_canvas_display display{};
    bool refreshWanted = false, fullWanted = false;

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
    int64_t lastPresentNs = 0, settleStartNs = 0, flashUntilNs = 0;
    int qualitySinceFull = 0, presents = 0, fullRefreshes = 0;
    float settleMsLast = 0;

    std::mutex statsMutex;  // guards the copies read by lpr_canvas_get_stats
    lpr_canvas_stats published{};

    // Search: its worker stops before the document closes.
    std::unique_ptr<Search> search;
    // Links: the one a tap hit (inputMutex), and the last web address tapped for the shell (linkMutex).
    PageLink tapped;
    bool tappedComment = false;  // inputMutex: the tap was on a comment (in pendingComment once followed)
    Comment tappedNote;          // inputMutex
    Comment pendingComment;      // linkMutex: the last tapped comment, for the shell
    std::unique_ptr<Comments> comments;
    int markedPage = -1;  // inputMutex: the comment shown on its page
    Rect markedArea;
    Selection selection;          // inputMutex
    lp_layers* layers = nullptr;  // docMutex; null when the document has none
    std::mutex linkMutex;
    std::string pendingUri;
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

void closeDocument(lpr_canvas* c) {
    if (c->search) c->search->stop();
    if (c->comments) c->comments->stop();
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        if (c->selection.text) lp_text_close(c->selection.text);
        c->selection = Selection{};
        c->markedPage = -1;
        c->tappedComment = false;
    }
    {
        std::lock_guard<std::mutex> lock(c->linkMutex);
        c->pendingComment = Comment{};
        c->pendingUri.clear();
    }
    c->scheduler->setDocument(nullptr, {});
    if (c->layers) lp_layers_close(c->layers);
    c->layers = nullptr;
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
            c->layout.set(widths, heights, c->layoutOptions);
            c->camera.setLayout(&c->layout);
            c->camera.goToPage(0);
            if (c->camera.paged())
                c->camera.fitPage();
            else
                c->camera.fitWidth();
            c->fullWanted = true;  // a new document clears the panel
        }
        if (lp_document_layers(doc, &c->layers) != LP_OK || lp_layers_count(c->layers) == 0) {
            if (c->layers) lp_layers_close(c->layers);
            c->layers = nullptr;
        }
        c->scheduler->setDocument(doc, std::move(pages), c->layers);
        ++c->docGeneration;  // the compositor drops the previous document's tiles
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    return LPR_OK;
}

int baseLevel(const lpr_canvas* c) {
    // A whole-page fallback about 256 pixels wide (one tile), kept for every visible page.
    const double w = std::max(1.0, c->layout.maxPageWidth());
    return std::clamp(int(std::floor(2 * std::log2(256.0 / w))), kMinLevel, kMaxLevel);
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
        it->second = {tex, int64_t(t.width) * t.height * 4, c->frame, t.content};
        c->gpuBytes += it->second.bytes;
    }
    c->uploadMsLast = float(msSince(start));
    return c->uploads.size();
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

void lpr_canvas_layout_init(lpr_canvas_layout* l) {
    if (!l) return;
    std::memset(l, 0, sizeof *l);
    l->size = sizeof *l;
    l->cover_alone = 1;
}

void lpr_canvas_set_layout(lpr_canvas* c, const lpr_canvas_layout* l) {
    if (!c || !l || l->size < sizeof *l) return;
    LayoutOptions o;
    o.horizontal = l->horizontal != 0;
    o.spreads = l->spreads != 0;
    o.coverAlone = l->cover_alone != 0;
    o.rightToLeft = l->right_to_left != 0;
    {
        std::lock_guard<std::mutex> docLock(c->docMutex);
        c->layoutOptions = o;
        std::vector<double> widths, heights;
        for (const PageSpec& s : c->pages) {
            widths.push_back(s.width);
            heights.push_back(s.height);
        }
        std::lock_guard<std::mutex> lock(c->inputMutex);
        const int page = c->camera.page();
        c->layout.set(std::move(widths), std::move(heights), o);
        if (c->layout.count() > 0) c->camera.relayout(page);
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_display_init(lpr_canvas_display* d) {
    if (!d) return;
    std::memset(d, 0, sizeof *d);
    d->size = sizeof *d;
    d->full_refresh_every = 8;
    d->saturation = 1;
}

void lpr_canvas_set_display(lpr_canvas* c, const lpr_canvas_display* d) {
    if (!c || !d || d->size < sizeof(lpr_canvas_display)) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        const bool wasEpaper = c->display.epaper != 0;
        c->display = *d;
        c->display.text_darkness = std::clamp(d->text_darkness, 0.f, 3.f);
        c->display.saturation = std::clamp(d->saturation > 0 ? d->saturation : 1.f, 0.f, 3.f);
        c->display.full_refresh_every = std::max(0, d->full_refresh_every);
        // E-paper: no motion. Every update must be final content, so no fling and no zoom animation.
        c->camera.flingEnabled = !d->epaper;
        c->camera.zoomDuration = d->epaper ? 0 : 0.22;
        c->camera.tapMenu = d->epaper != 0;  // the reading menu must open in continuous mode too
        c->refreshWanted = true;
        if (wasEpaper != (d->epaper != 0)) c->fullWanted = true;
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
    if (c) command(c, [&](Camera& cam) { cam.setPaged(paged != 0); });
}

void lpr_canvas_set_tap_turns(lpr_canvas* c, int on) {
    if (!c) return;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    c->camera.tapTurns = on != 0;
}

void lpr_canvas_turn(lpr_canvas* c, int delta) {
    if (c) command(c, [&](Camera& cam) { cam.turn(delta); });
}

void lpr_canvas_go_to_page(lpr_canvas* c, int page) {
    if (c) command(c, [&](Camera& cam) { cam.goToPage(page); });
}

void lpr_canvas_zoom_at(lpr_canvas* c, float factor, float x, float y) {
    if (!c || !(factor > 0) || !std::isfinite(x) || !std::isfinite(y)) return;
    command(c, [&](Camera& cam) {
        cam.stop();
        cam.zoomAround(factor, x, y);
    });
}

void lpr_canvas_scroll(lpr_canvas* c, float dx, float dy) {
    if (!c || !std::isfinite(dx) || !std::isfinite(dy)) return;
    command(c, [&](Camera& cam) {
        cam.stop();
        cam.panBy(-dx, -dy);
    });
}

void lpr_canvas_zoom_by(lpr_canvas* c, float factor) {
    if (!c || !(factor > 0)) return;
    command(c, [&](Camera& cam) { cam.zoomAround(factor, cam.viewWidth() / 2.0, cam.viewHeight() / 2.0); });
}

void lpr_canvas_fit(lpr_canvas* c) {
    if (c) command(c, [&](Camera& cam) { cam.paged() ? cam.fitPage() : cam.fitWidthKeeping(0.5); });
}

int lpr_canvas_current_page(lpr_canvas* c) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    return c->camera.page();
}

void lpr_canvas_go_to(lpr_canvas* c, int page, float y) {
    if (c) command(c, [&](Camera& cam) { cam.goToPoint(page, y); });
}

int lpr_canvas_reading_point(lpr_canvas* c, float* y) {
    if (y) *y = 0;
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    double at = 0;
    const int page = c->camera.readingPoint(&at);
    if (y) *y = float(at);
    return page;
}

int lpr_canvas_fingerprint(lpr_canvas* c, char out[65]) {
    if (!out) return 0;
    out[0] = 0;
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc || lp_document_fingerprint(c->doc, out) != LP_OK) {
        out[0] = 0;
        return 0;
    }
    return 1;
}

lpr_status lpr_canvas_outline(lpr_canvas* c, lpr_outline** out) {
    if (!c || !out) return LPR_ERR_ARGUMENT;
    *out = nullptr;
    auto* o = new (std::nothrow) lpr_outline;
    if (!o) return LPR_ERR_MEMORY;
    std::lock_guard<std::mutex> lock(c->docMutex);
    o->generation = c->docGeneration;
    lp_outline* src = nullptr;
    if (c->doc && lp_document_outline(c->doc, &src) == LP_OK && src) {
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
                if (a.page >= 0 && a.page < int(c->pages.size())) {
                    item.page = a.page;
                    item.y = targetY(c->pages[size_t(a.page)].box, a);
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
    // How far reading has gone, as a page number plus the part of that page read: the page under a point a
    // quarter of the way down the screen, or, where whole pages are on screen side by side or one at a time,
    // the last of them, read as far as the screen shows.
    const Rect v = c->camera.visible();
    const double big = 1e12;
    int read = 0;
    double part = 0;
    auto shown = [&](int page) {
        const Rect& p = layout.page(page);
        return std::clamp((std::min(v.bottom(), p.bottom()) - p.y) / p.h, 0.0, 1.0) - 1e-6;
    };
    int first = 0, last = -1;
    if (c->camera.paged()) {
        read = layout.spreadLast(layout.spreadOf(std::clamp(c->camera.page(), 0, layout.count() - 1)));
        part = shown(read);
    } else if (!layout.horizontal()) {
        const double point = v.y + 0.25 * v.h;
        layout.pagesIn({-big, -big, 2 * big, point + big}, &first, &last);
        read = std::max(0, last);
        const Rect& p = layout.page(read);
        part = std::clamp((point - p.y) / p.h, 0.0, 1.0);
    } else {
        const bool rtl = layout.rightToLeft();
        const double point = rtl ? v.right() - 0.25 * v.w : v.x + 0.25 * v.w;
        const Rect before = rtl ? Rect{point, -big, 2 * big, 2 * big} : Rect{-big, -big, point + big, 2 * big};
        layout.pagesIn(before, &first, &last);
        read = std::max(0, last);
        part = shown(read);
    }
    const double at = read + std::min(part, 0.9999);
    int best = -1;
    double bestAt = -1;
    for (int i = 0; i < int(o->items.size()); ++i) {
        const auto& it = o->items[size_t(i)];
        if (it.page < 0 || it.page >= layout.count()) continue;
        const double key = it.page + std::clamp(double(it.y), 0.0, 0.9999);
        if (key <= at && key >= bestAt) best = i, bestAt = key;
    }
    return best;
}

void lpr_canvas_stats_init(lpr_canvas_stats* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
}

namespace {

// Called by the camera with inputMutex held (from lpr_canvas_touch): the layout cannot change meanwhile.
bool hitLink(lpr_canvas* c, double sx, double sy) {
    const Camera& cam = c->camera;
    if (c->layout.count() == 0) return false;
    const double x = cam.x() + sx / cam.zoom(), y = cam.y() + sy / cam.zoom();
    int first = 0, last = -1;
    c->layout.pagesIn({x - 1, y - 1, 2, 2}, &first, &last);
    const double slop = kLinkSlopDp * c->options.density / cam.zoom();  // layout units
    std::vector<PageLink> links;
    for (int i = first; i <= last; ++i) {
        const Rect& pr = c->layout.page(i);
        if (x < pr.x - slop || x > pr.right() + slop || y < pr.y - slop || y > pr.bottom() + slop) continue;
        if (!c->scheduler->links(i, &links)) continue;
        // The topmost link (the last drawn) whose area, a little larger for fingers, holds the point.
        for (auto it = links.rbegin(); it != links.rend(); ++it)
            for (const Rect& f : it->areas) {
                const Rect r = onPage(pr, f);
                if (x >= r.x - slop && x <= r.right() + slop && y >= r.y - slop && y <= r.bottom() + slop) {
                    c->tapped = *it;
                    c->tappedComment = false;
                    return true;
                }
            }
    }
    // Then a note, or markup with something to read (free text shows its text already).
    std::vector<Comment> notes;
    for (int i = first; i <= last; ++i) {
        const Rect& pr = c->layout.page(i);
        if (!c->scheduler->comments(i, &notes)) continue;
        for (auto it = notes.rbegin(); it != notes.rend(); ++it) {
            const bool icon = it->type == "Text" || it->type == "FileAttachment" || it->type == "Sound";
            if (!icon && (it->type == "FreeText" || (it->contents.empty() && it->replies.empty()))) continue;
            const Rect r = onPage(pr, it->area);
            if (x >= r.x - slop && x <= r.right() + slop && y >= r.y - slop && y <= r.bottom() + slop) {
                c->tappedNote = *it;
                c->tappedComment = true;
                return true;
            }
        }
    }
    return false;
}

void followLink(lpr_canvas* c) {
    PageLink l;
    bool comment;
    Comment note;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        l = std::move(c->tapped);
        c->tapped = {};
        comment = c->tappedComment;
        c->tappedComment = false;
        if (comment) {
            note = std::move(c->tappedNote);
            c->markedPage = note.page;
            c->markedArea = note.area;
            c->refreshWanted = true;
        }
    }
    if (comment) {
        {
            std::lock_guard<std::mutex> lock(c->linkMutex);
            c->pendingComment = std::move(note);
        }
        if (c->options.wake) c->options.wake(c->options.wake_user);
        if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_COMMENT, 0);
        return;
    }
    if (l.kind == LP_ACTION_GOTO) {
        command(c, [&](Camera& cam) { cam.goToPoint(l.page, l.y); });
    } else if (l.kind == LP_ACTION_NAMED) {
        command(c, [&](Camera& cam) {
            const int n = c->layout.count(), p = cam.page();
            if (n == 0) return;
            if (l.name == "NextPage") cam.goToPage(std::min(n - 1, p + 1));
            if (l.name == "PrevPage") cam.goToPage(std::max(0, p - 1));
            if (l.name == "FirstPage") cam.goToPage(0);
            if (l.name == "LastPage") cam.goToPage(n - 1);
        });
    } else if (l.kind == LP_ACTION_URI) {
        {
            std::lock_guard<std::mutex> lock(c->linkMutex);
            c->pendingUri = l.uri;
        }
        if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_LINK, 0);
    }
}

}  // namespace

namespace {

// Called with inputMutex held. The page under a point of the view, or -1.
int pageAtScreen(lpr_canvas* c, double sx, double sy) {
    const Camera& cam = c->camera;
    if (c->layout.count() == 0) return -1;
    const double x = cam.x() + sx / cam.zoom(), y = cam.y() + sy / cam.zoom();
    int first = 0, last = -1;
    c->layout.pagesIn({x - 1, y - 1, 2, 2}, &first, &last);
    for (int i = first; i <= last; ++i) {
        const Rect& r = c->layout.page(i);
        if (x >= r.x && x <= r.right() && y >= r.y && y <= r.bottom()) return i;
    }
    return -1;
}

// A point of the view in the units of a page (it may lie outside the page).
void screenToPage(lpr_canvas* c, int page, double sx, double sy, double* px, double* py) {
    const Camera& cam = c->camera;
    const Rect& r = c->layout.page(page);
    const double x = cam.x() + sx / cam.zoom(), y = cam.y() + sy / cam.zoom();
    pagePoint(c->pages[size_t(page)].box, (x - r.x) / r.w, (y - r.y) / r.h, px, py);
}

void selectionRects(lpr_canvas* c) {
    Selection& s = c->selection;
    s.rects.clear();
    if (!s.text) return;
    const int count = s.last - s.first + 1;
    const int n = lp_text_selection(s.text, s.first, count, nullptr, 0);
    std::vector<lp_quad> quads(size_t(std::max(0, n)));
    lp_text_selection(s.text, s.first, count, quads.data(), n);
    for (const lp_quad& q : quads) s.rects.push_back(quadFraction(c->pages[size_t(s.page)].box, q));
}

void clearSelection(lpr_canvas* c) {
    Selection& s = c->selection;
    if (s.text) lp_text_close(s.text);
    s = Selection{};
}

// The handles' knobs on screen: below the start of the first line and the end of the last.
bool handlePoints(const lpr_canvas* c, const Camera& cam, const Selection& s, double knob, double* sx, double* sy,
                  double* ex, double* ey) {
    if (!s.active || s.rects.empty() || s.page < 0 || s.page >= c->layout.count()) return false;
    const Rect& pr = c->layout.page(s.page);
    const Rect a = onPage(pr, s.rects.front()), b = onPage(pr, s.rects.back());
    *sx = (a.x - cam.x()) * cam.zoom();
    *sy = (a.bottom() - cam.y()) * cam.zoom() + knob;
    *ex = (b.right() - cam.x()) * cam.zoom();
    *ey = (b.bottom() - cam.y()) * cam.zoom() + knob;
    return true;
}

// Selection gestures, before the camera sees the touch (inputMutex held). True when the touch was used here.
bool selectionTouch(lpr_canvas* c, const std::vector<Pointer>& p, double t, bool cancelled, bool* changed) {
    Selection& s = c->selection;
    const bool down = s.lastCount == 0 && p.size() == 1;
    s.lastCount = p.size();
    const double slop = c->camera.tapSlop;
    if (s.drag != Selection::Drag::None) {
        if (p.size() != 1 || cancelled) {
            s.drag = Selection::Drag::None;  // lifted (or a second finger): the selection stays
            *changed = true;
            return true;
        }
        // The finger holds a handle by its knob, below the line: the end is looked for where the line was.
        double px, py;
        screenToPage(c, s.page, p[0].x - s.grabDx, p[0].y - s.grabDy, &px, &py);
        const int hit = lp_text_hit(s.text, px, py, 1e9);  // the nearest character, wherever the finger is
        if (hit < 0) return true;
        const int first = s.first, last = s.last;
        switch (s.drag) {
            case Selection::Drag::Extend:
                s.first = std::min(s.wordFirst, hit);
                s.last = std::max(s.wordLast, hit);
                break;
            case Selection::Drag::Start: s.first = std::min(hit, s.last); break;
            case Selection::Drag::End: s.last = std::max(hit, s.first); break;
            case Selection::Drag::None: break;
        }
        if (s.first != first || s.last != last) {
            selectionRects(c);
            *changed = true;
        }
        return true;
    }
    if (!s.active) return false;
    if (down) {
        // A finger on a handle drags that end.
        const double knob = kKnobDp * c->options.density, reach = kHandleReachDp * c->options.density;
        double sx, sy, ex, ey;
        if (handlePoints(c, c->camera, s, knob, &sx, &sy, &ex, &ey)) {
            const double ds = std::hypot(p[0].x - sx, p[0].y - sy), de = std::hypot(p[0].x - ex, p[0].y - ey);
            if (std::min(ds, de) <= reach) {
                s.drag = ds <= de ? Selection::Drag::Start : Selection::Drag::End;
                // The middle of the line at that end, from the knob's place.
                const Camera& cam = c->camera;
                const Rect& pr = c->layout.page(s.page);
                const Rect line = onPage(pr, s.drag == Selection::Drag::Start ? s.rects.front() : s.rects.back());
                const double lx = s.drag == Selection::Drag::Start ? sx : ex;
                const double ly = (line.y + line.h / 2 - cam.y()) * cam.zoom();
                s.grabDx = p[0].x - lx;
                s.grabDy = p[0].y - ly;
                *changed = true;
                return true;
            }
        }
        s.tapX = p[0].x, s.tapY = p[0].y, s.tapT = t, s.tapMoved = false;
        return false;
    }
    if (!p.empty()) {
        if (std::hypot(p[0].x - s.tapX, p[0].y - s.tapY) > slop || p.size() > 1) s.tapMoved = true;
        return false;
    }
    // Lifted: a tap clears the selection and does nothing else (no page turn, no link, no menu).
    if (!cancelled && !s.tapMoved && t - s.tapT <= 0.5) {
        clearSelection(c);
        c->camera.touch({}, t, true);
        *changed = true;
        return true;
    }
    return false;
}

}  // namespace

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
    lpr_canvas_display_init(&c->display);
    auto wake = c->options.wake;
    void* user = c->options.wake_user;
    c->scheduler = std::make_unique<Scheduler>(c->options.threads, c->options.tile_size, [wake, user] {
        if (wake) wake(user);
    });
    if (c->options.fling_time_constant > 0) c->camera.flingTau = c->options.fling_time_constant;
    c->search = std::make_unique<Search>([c] {
        // New highlights: the screen is out of date (on e-paper too).
        {
            std::lock_guard<std::mutex> lock(c->inputMutex);
            c->refreshWanted = true;
        }
        if (c->options.wake) c->options.wake(c->options.wake_user);
    });
    c->comments = std::make_unique<Comments>([c] {
        if (c->options.wake) c->options.wake(c->options.wake_user);
    });
    c->camera.tapLink = [c](double sx, double sy) { return hitLink(c, sx, sy); };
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

lpr_status lpr_canvas_gpu_attach_metal(lpr_canvas* c, void* metalLayer) {
    if (!c || !metalLayer) return LPR_ERR_ARGUMENT;
    auto backend = createMetalBackend(metalLayer);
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
    bool selectionChanged = false, selected = false;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        before = c->camera.page();
        if (!selectionTouch(c, p, seconds(timeNs), cancelled != 0, &selectionChanged))
            action = c->camera.touch(p, seconds(timeNs), cancelled != 0);
        after = c->camera.page();
        selected = c->selection.active;
        if (selectionChanged) c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (action == Camera::Action::Link) followLink(c);
    if (!c->options.event) return;
    if (selectionChanged) c->options.event(c->options.event_user, LPR_EVENT_SELECTION, selected ? 1 : 0);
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
        c->settleStartNs = c->flashUntilNs = 0;
        c->qualitySinceFull = c->presents = c->fullRefreshes = 0;
    }
    ++c->frame;
    Camera cam;
    lpr_canvas_display display;
    int selPage = -1;
    std::vector<Rect> selRects;
    int markedPage = -1;
    Rect markedArea;
    bool animating, touching, refresh, full;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        animating = c->camera.advance(seconds(frameTimeNs));
        touching = c->camera.touching();
        cam = c->camera;
        display = c->display;
        markedPage = c->markedPage;
        markedArea = c->markedArea;
        if (c->selection.active) {
            selPage = c->selection.page;
            selRects = c->selection.rects;
        }
        refresh = c->refreshWanted;
        full = c->fullWanted;
    }
    const bool epaper = display.epaper != 0;
    const bool still = !animating && !touching;
    size_t uploaded = uploadTiles(c, kUploadBudgetMs);

    const int T = c->options.tile_size;
    const Rect view = cam.visible();
    const double z = cam.zoom();
    const int target = levelFor(z);
    const int base = std::min(baseLevel(c), target);
    c->zoom = z;
    c->level = target;
    int first = 0, last = -1;
    if (cam.paged() && c->layout.count() > 0) {
        // Only the spread read, even where the screen shows past its edges.
        first = cam.page();
        last = c->layout.spreadLast(c->layout.spreadOf(first));
    } else {
        c->layout.pagesIn(view, &first, &last);
    }
    c->firstVisible = cam.page();

    auto toScreen = [&](const Rect& r, int* x, int* y, int* w, int* h) {
        const double x0 = std::round((r.x - view.x) * z), y0 = std::round((r.y - view.y) * z);
        const double x1 = std::round((r.right() - view.x) * z), y1 = std::round((r.bottom() - view.y) * z);
        *x = int(x0), *y = int(y0), *w = int(x1 - x0), *h = int(y1 - y0);
    };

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
    // Sharp tiles on screen, nearest the centre first. The screen is complete when all are on the GPU.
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
            const size_t n = uploadTiles(c, 4);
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
    if (epaper && c->pages.empty()) {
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
        const uint32_t around = display.background ? display.background | 0xFF000000u : kBackground;
        c->backend->begin(cam.viewWidth(), cam.viewHeight(), epaper ? kEpaperBackground : around);
        waitMs = msSince(beginStart);
        c->backend->setTone(1.f + kDarknessGamma * display.text_darkness, display.saturation);
    }
    std::vector<std::pair<TileKey, uint32_t>> drawList;
    std::vector<std::pair<Rect, bool>> highlights;
    for (int i = first; i <= last; ++i) {
        const Rect& pr = c->layout.page(i);
        int x, y, w, h;
        toScreen(pr, &x, &y, &w, &h);
        if (present && c->backend) c->backend->fillRect(x, y, w, h, kPaper);
        // Everything cached for this page that is on screen, coarse first so that sharper tiles cover it.
        drawList.clear();
        for (auto& [k, t] : c->gpu) {
            if (k.page != i || k.level > target + 2) continue;
            const PageGrid g = pageGrid(c->pages[size_t(i)].box, pr.w, pr.h, k.level, T);
            if (!tileRect(pr, g, k.tx, k.ty, T).intersects(view)) continue;
            t.lastFrame = c->frame;
            drawList.push_back({k, t.texture});
        }
        if (!present || !c->backend) continue;
        std::stable_sort(drawList.begin(), drawList.end(),
                         [](const auto& a, const auto& b) { return a.first.level < b.first.level; });
        for (const auto& [k, tex] : drawList) {
            const PageGrid g = pageGrid(c->pages[size_t(i)].box, pr.w, pr.h, k.level, T);
            toScreen(tileRect(pr, g, k.tx, k.ty, T), &x, &y, &w, &h);
            c->backend->drawTexture(tex, x, y, w, h);
        }
        c->search->onPage(i, &highlights);
        for (const auto& [f, current] : highlights) {
            toScreen(onPage(pr, f), &x, &y, &w, &h);
            c->backend->blendRect(x, y, std::max(1, w), std::max(1, h), current ? kCurrentHit : kHit);
        }
        if (i == markedPage) {
            toScreen(onPage(pr, markedArea), &x, &y, &w, &h);
            const int e = std::max(1, int(std::lround(2 * c->options.density)));
            w = std::max(w, 1), h = std::max(h, 1);
            c->backend->blendRect(x, y, w, h, kMarked);
            c->backend->fillRect(x - e, y - e, w + 2 * e, e, kMarkedEdge);
            c->backend->fillRect(x - e, y + h, w + 2 * e, e, kMarkedEdge);
            c->backend->fillRect(x - e, y, e, h, kMarkedEdge);
            c->backend->fillRect(x + w, y, e, h, kMarkedEdge);
        }
        if (i == selPage)
            for (const Rect& f : selRects) {
                toScreen(onPage(pr, f), &x, &y, &w, &h);
                c->backend->blendRect(x, y, std::max(1, w), std::max(1, h), kSelection);
            }
    }
    if (present && c->backend && selPage >= first && selPage <= last && !selRects.empty()) {
        // Handles: a bar along each end of the selection and a knob below it.
        const double d = c->options.density;
        const int bar = std::max(1, int(std::lround(2 * d))), knob = int(std::lround(2 * kKnobDp * d));
        const Rect& pr = c->layout.page(selPage);
        int x, y, w, h;
        toScreen(onPage(pr, selRects.front()), &x, &y, &w, &h);
        c->backend->fillRect(x - bar / 2, y, bar, h, kHandle);
        c->backend->fillRect(x - knob / 2, y + h, knob, knob, kHandle);
        toScreen(onPage(pr, selRects.back()), &x, &y, &w, &h);
        c->backend->fillRect(x + w - bar / 2, y, bar, h, kHandle);
        c->backend->fillRect(x + w - knob / 2, y + h, knob, knob, kHandle);
    }
    if (present && c->backend) c->backend->end();
    if (present) {
        c->presented = key;
        c->presentedAny = true;
        c->presentedFast = update == LPR_UPDATE_FAST;
        c->presentedComplete = complete;
        c->lastPresentNs = frameTimeNs;
        ++c->presents;
    }

    // Wanted tiles: fallbacks of the visible pages, sharp tiles on screen, then what comes next.
    for (int i = first; i <= last; ++i) {
        std::vector<std::pair<double, TileKey>> b;
        addTiles(i, base, c->layout.page(i), b);
        for (auto& [d, k] : b) wanted.push_back(k);
    }
    for (auto& [d, k] : sharp) wanted.push_back(k);
    {
        std::lock_guard<std::mutex> lock(c->shownMutex);
        c->shownTiles = wanted;
        c->shownPages.clear();
        for (int i = first; i <= last; ++i) c->shownPages.insert(i);
    }
    std::vector<std::pair<double, TileKey>> pre;
    if (cam.paged() && c->layout.count() > 0) {
        // The rest of a zoomed spread, then the next and previous spreads, so that turns show at once.
        // A spread of another size opens at its own fit, so at the level of that fit.
        const int p = cam.page();
        const int s = c->layout.spreadOf(p);
        const bool atFit = z <= cam.fitPageZoom() * 1.001;
        const bool rtl = c->layout.rightToLeft();
        if (still && !atFit) {
            // A zoomed spread: the screens around this one (the next steps in reading order), not all of it,
            // which at a deep zoom is hundreds of tiles.
            const Rect around{view.x - view.w, view.y - view.h, view.w * 3, view.h * 3};
            for (int i = p; i <= last; ++i) addTiles(i, target, around, pre);
        }
        for (int ns : {s + 1, s - 1}) {
            if (ns < 0 || ns >= c->layout.spreadCount()) continue;
            const Rect& sr = c->layout.spread(ns);
            const int level = atFit ? levelFor(std::min(cam.viewWidth() / sr.w, cam.viewHeight() / sr.h)) : target;
            // Zoomed: only the screen a turn lands on (the start of the next spread, the end of the previous
            // one), not the whole spread at this zoom.
            const bool next = ns > s;
            const double lx = next == rtl ? sr.x : sr.right() - view.w;
            const Rect landing{lx, next ? sr.y : sr.bottom() - view.h, view.w, view.h};
            for (int n = c->layout.spreadFirst(ns); n <= c->layout.spreadLast(ns); ++n) {
                const Rect& nr = c->layout.page(n);
                addTiles(n, std::min(base, level), nr, pre);
                if (!still) continue;
                addTiles(n, level, atFit ? nr : landing, pre);
            }
        }
    } else {
        // One screen ahead in the direction of travel (onwards in reading order when at rest).
        Rect ahead = view;
        if (!c->layout.horizontal()) {
            ahead.y += (cam.velocityY() < 0 ? -1 : 1) * view.h;
        } else {
            const double v = cam.velocityX();
            const double onwards = c->layout.rightToLeft() ? -1 : 1;
            ahead.x += (v != 0 ? (v < 0 ? -1 : 1) : onwards) * view.w;
        }
        int pf0 = 0, pf1 = -1;
        c->layout.pagesIn(ahead, &pf0, &pf1);
        for (int i = pf0; i <= pf1; ++i) {
            addTiles(i, base, c->layout.page(i), pre);
            if (!animating) addTiles(i, target, ahead, pre);
        }
    }
    for (auto& [d, k] : pre) wanted.push_back(k);
    // Mark cached tiles that are wanted as used, so that eviction keeps them; ask only for the rest, once each.
    std::vector<TileKey> missing;
    std::unordered_set<TileKey, TileKeyHash> seen;
    const uint64_t content = c->scheduler->content();
    for (const TileKey& k : wanted) {
        if (!seen.insert(k).second) continue;
        auto it = c->gpu.find(k);
        if (it != c->gpu.end()) it->second.lastFrame = c->frame;
        // Out of date (a layer changed): shown meanwhile, asked for again.
        if (it == c->gpu.end() || it->second.content != content) missing.push_back(k);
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

size_t lpr_canvas_take_link(lpr_canvas* c, char* buf, size_t cap) {
    if (!c) return 0;
    std::string uri;
    {
        std::lock_guard<std::mutex> lock(c->linkMutex);
        if (!buf || cap == 0) return c->pendingUri.size();  // only measuring: kept
        uri.swap(c->pendingUri);
    }
    if (buf && cap > 0) {
        size_t n = std::min(uri.size(), cap - 1);
        while (n > 0 && n < uri.size() && (static_cast<unsigned char>(uri[n]) & 0xC0) == 0x80) --n;  // whole UTF-8
        std::memcpy(buf, uri.data(), n);
        buf[n] = '\0';
    }
    return uri.size();
}

void lpr_search_options_init(lpr_search_options* o) {
    if (!o) return;
    std::memset(o, 0, sizeof *o);
    o->size = sizeof *o;
}

void lpr_search_state_init(lpr_search_state* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
    s->current = -1;
}

void lpr_search_match_init(lpr_search_match* m) {
    if (!m) return;
    std::memset(m, 0, sizeof *m);
    m->size = sizeof *m;
}

lpr_status lpr_canvas_search(lpr_canvas* c, const char* query, const lpr_search_options* options) {
    if (!c || !query || (options && options->size < sizeof(lpr_search_options))) return LPR_ERR_ARGUMENT;
    lp_search_options so;
    lp_search_options_init(&so);
    if (options) {
        so.match_case = options->match_case;
        so.match_diacritics = options->match_diacritics;
        so.whole_word = options->whole_word;
    }
    std::lock_guard<std::mutex> lock(c->docMutex);  // the document stays open while the worker starts
    if (!c->doc) return LPR_ERR_ARGUMENT;
    if (!*query) {
        c->search->stop();
    } else {
        std::vector<lp_page_box> boxes;
        boxes.reserve(c->pages.size());
        for (const PageSpec& p : c->pages) boxes.push_back(p.box);
        int from;
        {
            std::lock_guard<std::mutex> input(c->inputMutex);
            from = c->camera.page();
        }
        c->search->start(c->doc, std::move(boxes), query, so, from);
    }
    {
        std::lock_guard<std::mutex> input(c->inputMutex);
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    return LPR_OK;
}

void lpr_canvas_search_clear(lpr_canvas* c) {
    if (!c) return;
    c->search->stop();
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_search_state(lpr_canvas* c, lpr_search_state* out) {
    if (!c || !out || out->size < sizeof(lpr_search_state)) return;
    out->active = c->search->active() ? 1 : 0;
    out->done = c->search->done() ? 1 : 0;
    out->count = c->search->count();
    out->pages_searched = c->search->pagesSearched();
    out->current = c->search->current();
}

lpr_status lpr_canvas_search_get(lpr_canvas* c, int index, lpr_search_match* out) {
    if (!c || !out || out->size < sizeof(lpr_search_match)) return LPR_ERR_ARGUMENT;
    SearchMatch m;
    if (!c->search->get(index, &m)) return LPR_ERR_ARGUMENT;
    out->page = m.page;
    size_t n = std::min(m.snippet.size(), sizeof out->snippet - 1);
    while (n > 0 && n < m.snippet.size() && (static_cast<unsigned char>(m.snippet[n]) & 0xC0) == 0x80) --n;
    std::memcpy(out->snippet, m.snippet.data(), n);
    out->snippet[n] = '\0';
    out->match_offset = std::min(m.offset, int(n));
    out->match_length = std::max(0, std::min(m.length, int(n) - out->match_offset));
    return LPR_OK;
}

void lpr_canvas_search_show(lpr_canvas* c, int index) {
    if (!c) return;
    SearchMatch m;
    if (!c->search->get(index, &m)) return;
    c->search->setCurrent(index);
    const double top = m.rects.empty() ? 0 : m.rects.front().y;
    command(c, [&](Camera& cam) {
        if (m.page < 0 || m.page >= c->layout.count()) return;
        // Continuous: the match a third of the way down the screen, not at its very top.
        const double screen = cam.viewHeight() / cam.zoom() / std::max(1.0, c->layout.page(m.page).h);
        cam.goToPoint(m.page, float(std::max(0.0, top - screen / 3)));
        c->refreshWanted = true;
    });
}

int lpr_canvas_search_step(lpr_canvas* c, int direction) {
    if (!c) return -1;
    const int n = c->search->count();
    if (n == 0) return -1;
    int i = c->search->current();
    if (i < 0) {
        i = c->search->firstFrom(lpr_canvas_current_page(c));
        if (direction < 0) i = (i + n - 1) % n;
    } else {
        i = direction < 0 ? (i + n - 1) % n : (i + 1) % n;
    }
    lpr_canvas_search_show(c, i);
    return i;
}

int lpr_canvas_select_at(lpr_canvas* c, float x, float y) {
    if (!c || !std::isfinite(x) || !std::isfinite(y)) return 0;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        const int page = pageAtScreen(c, x, y);
        if (page < 0) return 0;
        lp_text* text = c->scheduler->pageText(page);
        if (!text) return 0;
        double px, py;
        screenToPage(c, page, x, y, &px, &py);
        const int hit = lp_text_hit(text, px, py, kSelectTolerance);
        if (hit < 0) {
            lp_text_close(text);
            return 0;
        }
        int first = hit;
        int len = lp_text_word(text, hit, &first);
        if (len <= 0) first = hit, len = 1;
        const bool fingerDown = c->camera.touching();
        clearSelection(c);
        Selection& s = c->selection;
        s.active = true;
        s.page = page;
        s.text = text;
        s.first = s.wordFirst = first;
        s.last = s.wordLast = first + len - 1;
        // With the finger still down it extends the selection; selected without one, the next touch is new.
        s.drag = fingerDown ? Selection::Drag::Extend : Selection::Drag::None;
        s.grabDx = s.grabDy = 0;
        s.lastCount = fingerDown ? 1 : 0;
        selectionRects(c);
        c->camera.touch({}, 0, true);  // the finger now extends the selection: no pan, no fling
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_SELECTION, 1);
    return 1;
}

void lpr_canvas_select_clear(lpr_canvas* c) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        if (!c->selection.active) return;
        clearSelection(c);
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_SELECTION, 0);
}

void lpr_selection_init(lpr_selection* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
    s->page = -1;
}

void lpr_canvas_selection(lpr_canvas* c, lpr_selection* out) {
    if (!c || !out || out->size < sizeof(lpr_selection)) return;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    const Selection& s = c->selection;
    const Camera& cam = c->camera;
    out->active = s.active ? 1 : 0;
    out->page = s.active ? s.page : -1;
    out->dragging = s.drag != Selection::Drag::None ? 1 : 0;
    out->x0 = out->y0 = out->x1 = out->y1 = 0;
    if (!s.active || s.rects.empty()) return;
    const Rect& pr = c->layout.page(s.page);
    double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    for (const Rect& f : s.rects) {
        const Rect r = onPage(pr, f);
        x0 = std::min(x0, r.x), y0 = std::min(y0, r.y), x1 = std::max(x1, r.right()), y1 = std::max(y1, r.bottom());
    }
    out->x0 = float((x0 - cam.x()) * cam.zoom());
    out->y0 = float((y0 - cam.y()) * cam.zoom());
    out->x1 = float((x1 - cam.x()) * cam.zoom());
    out->y1 = float((y1 - cam.y()) * cam.zoom());
}

size_t lpr_canvas_selection_text(lpr_canvas* c, char* buf, size_t cap) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    const Selection& s = c->selection;
    if (!s.active || !s.text) {
        if (buf && cap > 0) buf[0] = '\0';
        return 0;
    }
    return lp_text_plain(s.text, s.first, s.last - s.first + 1, buf, cap);
}

namespace {

// Copies a UTF-8 string, cut to cap at a character, NUL-terminated.
void copyUtf8(const char* src, char* dst, size_t cap) {
    if (cap == 0) return;
    size_t n = std::min(std::strlen(src), cap - 1);
    while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
    std::memcpy(dst, src, n);
    dst[n] = '\0';
}

}  // namespace

int lpr_canvas_layer_rows(lpr_canvas* c) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->layers) return 0;
    const int rows = lp_layers_row_count(c->layers);
    return rows > 0 ? rows : lp_layers_count(c->layers);  // no panel order: every layer, flat
}

void lpr_layer_row_init(lpr_layer_row* row) {
    if (!row) return;
    std::memset(row, 0, sizeof *row);
    row->size = sizeof *row;
    row->layer = -1;
}

int lpr_canvas_layer_row(lpr_canvas* c, int index, lpr_layer_row* out) {
    if (!c || !out || out->size < sizeof(lpr_layer_row)) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->layers || index < 0) return 0;
    lp_layer_row row;
    lp_layer_row_init(&row);
    if (lp_layers_row_count(c->layers) > 0) {
        if (lp_layers_get_row(c->layers, index, &row) != LP_OK) return 0;
    } else {
        if (index >= lp_layers_count(c->layers)) return 0;
        row.layer = index;
    }
    out->layer = row.layer;
    out->depth = row.depth;
    out->visible = out->locked = 0;
    const char* name = row.label ? row.label : "";
    if (row.layer >= 0) {
        lp_layer layer;
        lp_layer_init(&layer);
        if (lp_layers_get(c->layers, row.layer, &layer) != LP_OK) return 0;
        name = layer.name ? layer.name : "";
        out->visible = layer.visible ? 1 : 0;
        out->locked = layer.locked ? 1 : 0;
    }
    copyUtf8(name, out->name, sizeof out->name);
    return 1;
}

void lpr_canvas_set_layer_visible(lpr_canvas* c, int layer, int visible) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        if (!c->layers || layer < 0 || layer >= lp_layers_count(c->layers)) return;
        if (lp_layers_set_visible(c->layers, layer, visible ? 1 : 0) != LP_OK) return;
        c->scheduler->refresh();
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_reset_layers(lpr_canvas* c) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        if (!c->layers || lp_layers_apply_config(c->layers, -1) != LP_OK) return;
        c->scheduler->refresh();
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

namespace {

// The comment a public index names: the list's, or the last tapped one.
bool commentAt(lpr_canvas* c, int index, Comment* out) {
    if (index == LPR_COMMENT_TAPPED) {
        std::lock_guard<std::mutex> lock(c->linkMutex);
        if (c->pendingComment.page < 0) return false;
        *out = c->pendingComment;
        return true;
    }
    return c->comments->get(index, out);
}

}  // namespace

void lpr_comments_state_init(lpr_comments_state* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
}

void lpr_canvas_comments_load(lpr_canvas* c) {
    if (!c) return;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc) return;
    std::vector<lp_page_box> boxes;
    for (const PageSpec& p : c->pages) boxes.push_back(p.box);
    c->comments->start(c->doc, std::move(boxes), c->docGeneration);
}

void lpr_canvas_comments_state(lpr_canvas* c, lpr_comments_state* out) {
    if (!c || !out || out->size < sizeof(lpr_comments_state)) return;
    out->active = c->comments->active() ? 1 : 0;
    out->done = c->comments->done() ? 1 : 0;
    out->count = c->comments->count();
    out->pages_scanned = c->comments->pagesScanned();
}

void lpr_comment_init(lpr_comment* comment) {
    if (!comment) return;
    std::memset(comment, 0, sizeof *comment);
    comment->size = sizeof *comment;
    comment->page = -1;
}

int lpr_canvas_comment(lpr_canvas* c, int index, lpr_comment* out) {
    if (!c || !out || out->size < sizeof(lpr_comment)) return 0;
    Comment m;
    if (!commentAt(c, index, &m)) return 0;
    out->page = m.page;
    out->replies = int(m.replies.size());
    out->has_color = m.hasColor ? 1 : 0;
    out->color = m.color;
    copyUtf8(m.type.c_str(), out->type, sizeof out->type);
    copyUtf8(m.author.c_str(), out->author, sizeof out->author);
    copyUtf8(m.subject.c_str(), out->subject, sizeof out->subject);
    copyUtf8(m.date.c_str(), out->date, sizeof out->date);
    copyUtf8(m.state.c_str(), out->state, sizeof out->state);
    return 1;
}

void lpr_comment_reply_init(lpr_comment_reply* reply) {
    if (!reply) return;
    std::memset(reply, 0, sizeof *reply);
    reply->size = sizeof *reply;
}

int lpr_canvas_comment_reply(lpr_canvas* c, int index, int reply, lpr_comment_reply* out) {
    if (!c || !out || out->size < sizeof(lpr_comment_reply)) return 0;
    Comment m;
    if (!commentAt(c, index, &m) || reply < 0 || size_t(reply) >= m.replies.size()) return 0;
    copyUtf8(m.replies[size_t(reply)].author.c_str(), out->author, sizeof out->author);
    copyUtf8(m.replies[size_t(reply)].date.c_str(), out->date, sizeof out->date);
    return 1;
}

size_t lpr_canvas_comment_text(lpr_canvas* c, int index, int reply, char* buf, size_t cap) {
    if (buf && cap > 0) buf[0] = '\0';
    if (!c) return 0;
    Comment m;
    if (!commentAt(c, index, &m)) return 0;
    const std::string* text = &m.contents;
    if (reply >= 0) {
        if (size_t(reply) >= m.replies.size()) return 0;
        text = &m.replies[size_t(reply)].contents;
    }
    if (buf && cap > 0) copyUtf8(text->c_str(), buf, cap);
    return text->size();
}

void lpr_canvas_comment_show(lpr_canvas* c, int index) {
    if (!c) return;
    Comment m;
    if (!commentAt(c, index, &m)) return;
    command(c, [&](Camera& cam) {
        if (m.page < 0 || m.page >= c->layout.count()) return;
        c->markedPage = m.page;
        c->markedArea = m.area;
        // Continuous: the comment a third of the way down the screen.
        const double screen = cam.viewHeight() / cam.zoom() / std::max(1.0, c->layout.page(m.page).h);
        cam.goToPoint(m.page, float(std::max(0.0, m.area.y - screen / 3)));
        c->refreshWanted = true;
    });
}

void lpr_canvas_comment_unmark(lpr_canvas* c) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        if (c->markedPage < 0) return;
        c->markedPage = -1;
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}
