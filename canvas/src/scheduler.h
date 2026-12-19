// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Renders tiles on worker threads with lp_page_render. It lives in its own files so that it can be
// removed when the engine's view layer takes over tile scheduling.
#pragma once

#include <laminapdf/laminapdf.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "comments.h"
#include "geometry.h"
#include "tiles.h"

namespace lpr::canvas {

struct RenderedTile {
    TileKey key;
    int width = 0, height = 0;
    std::vector<uint8_t> pixels;  // LP_PIXEL_NATIVE, stride width * 4
    uint64_t content = 0;         // the content version it was drawn with (see Scheduler::refresh)
};

// A link of a page: where it is (fractions of the displayed page) and what it does.
struct PageLink {
    std::vector<Rect> areas;
    lp_action_kind kind = LP_ACTION_NONE;
    int page = -1;     // LP_ACTION_GOTO: the target page
    float y = 0;       // and where its view starts, 0..1 of the page height
    std::string uri;   // LP_ACTION_URI
    std::string name;  // LP_ACTION_NAMED: NextPage, PrevPage, FirstPage, LastPage
};

struct PageSpec {
    lp_page_box box;
    double width, height;  // points, as displayed
};

class Scheduler {
public:
    Scheduler(int threads, int tileSize, std::function<void()> wake);
    ~Scheduler();
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    // Replaces the document (nullptr: none). Waits for running renders; drops queued and finished tiles.
    // The scheduler does not own the document.
    // layers: which layers renders show (owned by the caller, kept until the next setDocument); may be null.
    void setDocument(lp_document* doc, std::vector<PageSpec> pages, lp_layers* layers = nullptr);
    // What the pages show changed (a layer turned on or off): every tile is drawn again; tiles drawn before
    // carry an older content version, so the caller can keep showing them until their replacements come.
    void refresh();
    uint64_t content() const { return content_.load(); }
    // The tiles wanted now, most important first. Replaces what was queued; tiles being rendered or
    // finished are not queued again.
    void submit(const std::vector<TileKey>& wanted);
    // Moves up to max finished tiles into out (appended).
    void takeCompleted(std::vector<RenderedTile>& out, size_t max);
    // Memory pressure: drops finished tiles other than keep, and closes cached pages other than keepPages.
    void trim(const std::vector<TileKey>& keep, const std::unordered_set<int>& keepPages);
    size_t completedBytes() const;
    // Workers wait for uploads: finished tiles reached the limit.
    bool paused() const;
    bool hasCompleted() const;

    int queued() const;
    int rendering() const { return rendering_.load(); }
    int rendered() const { return rendered_.load(); }
    double renderMsAverage() const;
    int pagesLoaded() const;
    // The text of a page that is loaded for drawing (the caller closes it); null when it is not loaded.
    lp_text* pageText(int page);
    // The links of a page that has been loaded for drawing; false when it has not been loaded yet.
    bool links(int page, std::vector<PageLink>* out) const;
    // The comments of a page that has been loaded for drawing; false when it has not been loaded yet.
    bool comments(int page, std::vector<Comment>* out) const;
    int tileSize() const { return tileSize_; }

private:
    struct PageSlot {
        std::mutex m;
        lp_page* page = nullptr;
        bool failed = false;
        ~PageSlot() {
            if (page) lp_page_close(page);
        }
    };
    void worker();
    // Called with m_ held; a page dropped from the cache is moved to 'evicted', to be released unlocked.
    std::shared_ptr<PageSlot> slotFor(int index, std::shared_ptr<PageSlot>& evicted);
    void render(const TileKey& key, uint64_t generation);

    const int tileSize_;
    std::function<void()> wake_;
    std::vector<std::thread> threads_;

    mutable std::mutex m_;
    std::condition_variable cv_, idle_;
    bool stop_ = false;
    uint64_t generation_ = 0;
    std::atomic<uint64_t> content_{0};
    lp_layers* layers_ = nullptr;
    lp_document* doc_ = nullptr;
    std::map<int, std::vector<Comment>> comments_;
    std::vector<PageSpec> pages_;
    std::vector<TileKey> queue_;  // most important first
    size_t queueHead_ = 0;
    std::unordered_set<TileKey, TileKeyHash> inFlight_, done_;
    std::vector<RenderedTile> completed_;
    size_t completedBytes_ = 0;  // pixels waiting for upload; workers pause at kCompletedLimit
    static constexpr size_t kCompletedLimit = size_t(16) << 20;
    struct CachedPage {
        std::shared_ptr<PageSlot> slot;
        uint64_t lastUse;
    };
    std::map<int, CachedPage> pageCache_;
    std::map<int, std::vector<PageLink>> links_;  // every page loaded since the document was set
    uint64_t useClock_ = 0;
    static constexpr size_t kPagesKept = 8;

    std::atomic<int> rendering_{0}, rendered_{0};
    std::atomic<int64_t> renderMicros_{0};
};

}  // namespace lpr::canvas
