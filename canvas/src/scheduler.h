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

#include "tiles.h"

namespace lamina::capi {
class DiskCache;
}

namespace lpr::canvas {

struct RenderedTile {
    TileKey key;
    int width = 0, height = 0;
    std::vector<uint8_t> pixels;  // LP_PIXEL_NATIVE, stride width * 4
};

struct PageSpec {
    lp_page_box box;
    double width, height;  // points, as displayed
};

class Scheduler {
public:
    // diskCacheDir: folder for rendered tiles kept between runs (empty = none); diskCacheLimit 0 = 256 MiB.
    Scheduler(int threads, int tileSize, std::function<void()> wake, std::string diskCacheDir = {},
              uint64_t diskCacheLimit = 0, double density = 1);
    ~Scheduler();
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    // Replaces the document (nullptr: none). Waits for running renders; drops queued and finished tiles.
    // keep_tiles: same document with more pages (the tiles already rendered stay valid).
    // The page list is shared with the canvas. The scheduler does not own the document.
    void setDocument(lp_document* doc, std::shared_ptr<const std::vector<PageSpec>> pages, bool keep_tiles = false);
    // The document's cancel token (owned by the canvas), passed to page loads and renders.
    void setCancel(lp_cancel* cancel);
    // Optional: progress of page loads, called on the worker thread (bytes of the current content stream
    // consumed and its total).
    void setProgress(std::function<void(int64_t, int64_t)> progress);
    // Byte budget for cached pages (decoded page objects); 0 = keep none, negative = no limit.
    void setPageCacheBudget(int64_t bytes);
    // Reading direction (+1 forward, -1 backward) and current page: the page and its neighbours stay
    // cached while other pages are evicted by the budget.
    void setPrefetchHint(int direction, int page);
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
    int tilesFromDisk() const { return tilesFromDisk_.load(); }
    double renderMsAverage() const;
    int pagesLoaded() const;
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
    // Called with m_ held; pages dropped from the cache are appended to 'evicted', to be released unlocked.
    std::shared_ptr<PageSlot> slotFor(int index, std::vector<std::shared_ptr<PageSlot>>& evicted);
    void render(const TileKey& key, uint64_t generation);
    uint64_t cacheKey(const TileKey& key) const;

    const int tileSize_;
    std::function<void()> wake_;
    std::vector<std::thread> threads_;

    mutable std::mutex m_;
    std::condition_variable cv_, idle_;
    bool stop_ = false;
    uint64_t generation_ = 0;
    lp_document* doc_ = nullptr;
    lp_cancel* cancel_ = nullptr;
    std::function<void(int64_t, int64_t)> progress_;
    std::unique_ptr<lamina::capi::DiskCache> disk_;
    std::string docId_;  // fingerprint of doc_: the disk cache folder per document
    double density_ = 1;
    std::shared_ptr<const std::vector<PageSpec>> pages_;
    std::vector<TileKey> queue_;  // most important first
    size_t queueHead_ = 0;
    std::unordered_set<TileKey, TileKeyHash> inFlight_, done_;
    std::vector<RenderedTile> completed_;
    size_t completedBytes_ = 0;  // pixels waiting for upload; workers pause at kCompletedLimit
    static constexpr size_t kCompletedLimit = size_t(16) << 20;
    struct CachedPage {
        std::shared_ptr<PageSlot> slot;
        uint64_t lastUse;
        int64_t bytes = 0;
    };
    std::map<int, CachedPage> pageCache_;
    int64_t pageCacheBytes_ = 0;
    int64_t pageBudgetBytes_ = int64_t(64) << 20;
    int prefetchPage_ = -1;
    uint64_t useClock_ = 0;
    bool pinned(int page) const {
        return prefetchPage_ >= 0 && page >= prefetchPage_ - 1 && page <= prefetchPage_ + 1;
    }

    std::atomic<int> rendering_{0}, rendered_{0}, tilesFromDisk_{0};
    std::atomic<int64_t> renderMicros_{0};
};

}  // namespace lpr::canvas
