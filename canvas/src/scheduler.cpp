// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "scheduler.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

#include "disk_cache.h"

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace lpr::canvas {

namespace {
void progressTrampoline(void* user, int64_t done, int64_t total) {
    const auto* fn = static_cast<const std::function<void(int64_t, int64_t)>*>(user);
    if (fn && *fn) (*fn)(done, total);
}
}  // namespace

Scheduler::Scheduler(int threads, int tileSize, std::function<void()> wake, std::string diskCacheDir,
                     uint64_t diskCacheLimit, double density)
    : tileSize_(tileSize), wake_(std::move(wake)), density_(density > 0 ? density : 1.0) {
    if (!diskCacheDir.empty()) {
        try {
            disk_ = std::make_unique<lamina::capi::DiskCache>(diskCacheDir,
                                                              diskCacheLimit ? diskCacheLimit : (uint64_t(256) << 20));
        } catch (...) {
            disk_.reset();  // an unusable cache folder only loses the cache, not the reader
        }
    }
    threads = std::max(1, threads);
    for (int i = 0; i < threads; ++i) threads_.emplace_back([this] { worker(); });
}

Scheduler::~Scheduler() {
    {
        std::lock_guard<std::mutex> lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    for (std::thread& t : threads_) t.join();
}

void Scheduler::setDocument(lp_document* doc, std::shared_ptr<const std::vector<PageSpec>> pages, bool keep_tiles) {
    char fp[65] = {};
    if (doc && lp_document_fingerprint(doc, fp) != LP_OK) fp[0] = 0;
    std::unique_lock<std::mutex> lock(m_);
    ++generation_;
    queue_.clear();
    queueHead_ = 0;
    idle_.wait(lock, [this] { return inFlight_.empty(); });
    std::map<int, CachedPage> oldPages;
    if (!keep_tiles) {
        done_.clear();
        completed_.clear();
        completedBytes_ = 0;
        oldPages.swap(pageCache_);  // closed below, after the lock is released
        pageCacheBytes_ = 0;
        prefetchPage_ = -1;
        rendered_ = 0;
        renderMicros_ = 0;
        tilesFromDisk_ = 0;
    }
    lock.unlock();
    oldPages.clear();
    lock.lock();
    doc_ = doc;
    docId_ = doc ? fp : "";
    pages_ = std::move(pages);
}

void Scheduler::setCancel(lp_cancel* cancel) {
    std::lock_guard<std::mutex> lock(m_);
    cancel_ = cancel;
}

void Scheduler::setProgress(std::function<void(int64_t, int64_t)> progress) {
    std::lock_guard<std::mutex> lock(m_);
    progress_ = std::move(progress);
}

void Scheduler::setPageCacheBudget(int64_t bytes) {
    std::lock_guard<std::mutex> lock(m_);
    pageBudgetBytes_ = bytes;
}

void Scheduler::setPrefetchHint(int direction, int page) {
    std::lock_guard<std::mutex> lock(m_);
    (void)direction;
    prefetchPage_ = page;
}

void Scheduler::submit(const std::vector<TileKey>& wanted) {
    {
        std::lock_guard<std::mutex> lock(m_);
        queue_.clear();
        queueHead_ = 0;
        for (const TileKey& k : wanted)
            if (!inFlight_.count(k) && !done_.count(k)) queue_.push_back(k);
        // Finished tiles that are no longer wanted would wait for upload ahead of the ones the screen needs
        // (and push useful tiles out of the GPU cache): drop them.
        std::unordered_set<TileKey, TileKeyHash> keep(wanted.begin(), wanted.end());
        auto stale = std::stable_partition(completed_.begin(), completed_.end(),
                                           [&](const RenderedTile& t) { return keep.count(t.key) != 0; });
        for (auto it = stale; it != completed_.end(); ++it) {
            done_.erase(it->key);
            completedBytes_ -= it->pixels.size();
        }
        completed_.erase(stale, completed_.end());
    }
    cv_.notify_all();
}

void Scheduler::takeCompleted(std::vector<RenderedTile>& out, size_t max) {
    bool resume;
    {
        std::lock_guard<std::mutex> lock(m_);
        const bool paused = completedBytes_ >= kCompletedLimit;
        const size_t n = std::min(max, completed_.size());
        for (size_t i = 0; i < n; ++i) {
            done_.erase(completed_[i].key);
            completedBytes_ -= completed_[i].pixels.size();
            out.push_back(std::move(completed_[i]));
        }
        completed_.erase(completed_.begin(), completed_.begin() + long(n));
        resume = paused && completedBytes_ < kCompletedLimit;
    }
    if (resume) cv_.notify_all();
}

void Scheduler::trim(const std::vector<TileKey>& keep, const std::unordered_set<int>& keepPages) {
    std::map<int, CachedPage> closed;  // closing pages takes time: after the lock is released
    {
        std::lock_guard<std::mutex> lock(m_);
        std::unordered_set<TileKey, TileKeyHash> kept(keep.begin(), keep.end());
        auto stale = std::stable_partition(completed_.begin(), completed_.end(),
                                           [&](const RenderedTile& t) { return kept.count(t.key) != 0; });
        for (auto it = stale; it != completed_.end(); ++it) {
            done_.erase(it->key);
            completedBytes_ -= it->pixels.size();
        }
        completed_.erase(stale, completed_.end());
        for (auto it = pageCache_.begin(); it != pageCache_.end();) {
            if (keepPages.count(it->first)) {
                ++it;
            } else {
                pageCacheBytes_ -= it->second.bytes;
                closed.insert(*it);
                it = pageCache_.erase(it);
            }
        }
    }
    cv_.notify_all();
}

size_t Scheduler::completedBytes() const {
    std::lock_guard<std::mutex> lock(m_);
    return completedBytes_;
}

bool Scheduler::paused() const {
    std::lock_guard<std::mutex> lock(m_);
    return completedBytes_ >= kCompletedLimit;
}

bool Scheduler::hasCompleted() const {
    std::lock_guard<std::mutex> lock(m_);
    return !completed_.empty();
}

int Scheduler::queued() const {
    std::lock_guard<std::mutex> lock(m_);
    return int(queue_.size() - queueHead_);
}

double Scheduler::renderMsAverage() const {
    const int n = rendered_.load();
    return n ? double(renderMicros_.load()) / 1000.0 / n : 0.0;
}

int Scheduler::pagesLoaded() const {
    std::lock_guard<std::mutex> lock(m_);
    return int(pageCache_.size());
}

std::shared_ptr<Scheduler::PageSlot> Scheduler::slotFor(int index,
                                                       std::vector<std::shared_ptr<PageSlot>>& evicted) {
    auto it = pageCache_.find(index);
    if (it != pageCache_.end()) {
        it->second.lastUse = ++useClock_;
        return it->second.slot;
    }
    // Over the byte budget: evict the least recently used pages that are not the current one or its
    // neighbours (closing a page takes time: done outside the lock).
    while (pageBudgetBytes_ >= 0 && pageCacheBytes_ > pageBudgetBytes_) {
        auto oldest = pageCache_.end();
        for (auto it2 = pageCache_.begin(); it2 != pageCache_.end(); ++it2) {
            if (pinned(it2->first)) continue;
            if (oldest == pageCache_.end() || it2->second.lastUse < oldest->second.lastUse) oldest = it2;
        }
        if (oldest == pageCache_.end()) break;
        pageCacheBytes_ -= oldest->second.bytes;
        evicted.push_back(std::move(oldest->second.slot));
        pageCache_.erase(oldest);
    }
    auto slot = std::make_shared<PageSlot>();
    pageCache_[index] = {slot, ++useClock_, 0};
    return slot;
}

void Scheduler::worker() {
#if defined(__linux__)
    // Below the UI and compositor threads, so that rendering never delays a frame.
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
#endif
    for (;;) {
        TileKey key;
        uint64_t generation;
        {
            std::unique_lock<std::mutex> lock(m_);
            // Finished tiles wait for upload in memory: past the limit, wait until the screen takes some.
            cv_.wait(lock,
                     [this] { return stop_ || (queueHead_ < queue_.size() && completedBytes_ < kCompletedLimit); });
            if (stop_) return;
            key = queue_[queueHead_++];
            inFlight_.insert(key);
            generation = generation_;
        }
        ++rendering_;
        try {
            render(key, generation);
        } catch (...) {
            // An allocation failed (very low memory): skip this tile; the next submit asks again.
        }
        --rendering_;
        bool notify = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            inFlight_.erase(key);
            notify = inFlight_.empty();
        }
        if (notify) idle_.notify_all();
    }
}

uint64_t Scheduler::cacheKey(const TileKey& key) const {
    // Everything that changes the tile's pixels: page, level, grid cell, tile edge and density.
    char buf[128];
    const int n = std::snprintf(buf, sizeof buf, "%d|%d|%d|%d|%d|%.17g", key.page, key.level, key.tx, key.ty,
                                tileSize_, density_);
    uint64_t h = 14695981039346656037ull;  // FNV-1a
    for (int i = 0; i < n && i < int(sizeof buf) - 1; ++i) {
        h ^= uint8_t(buf[i]);
        h *= 1099511628211ull;
    }
    return h;
}

void Scheduler::render(const TileKey& key, uint64_t generation) {
    const auto start = std::chrono::steady_clock::now();
    std::shared_ptr<PageSlot> slot;
    std::vector<std::shared_ptr<PageSlot>> evicted;
    lp_document* doc;
    lp_cancel* cancel;
    PageSpec spec;
    std::string docId;
    std::function<void(int64_t, int64_t)> progress;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (generation != generation_ || !doc_ || !pages_ || key.page < 0 || size_t(key.page) >= pages_->size()) return;
        slot = slotFor(key.page, evicted);
        doc = doc_;
        cancel = cancel_;
        progress = progress_;
        docId = docId_;
        spec = (*pages_)[size_t(key.page)];
    }
    evicted.clear();

    const PageGrid grid = pageGrid(spec.box, spec.width, spec.height, key.level, tileSize_);
    RenderedTile out;
    out.key = key;
    canvas::tileBitmapSize(grid, key.tx, key.ty, tileSize_, &out.width, &out.height);
    if (out.width <= 0 || out.height <= 0) return;
    out.pixels.assign(size_t(out.width) * size_t(out.height) * 4, 0xFF);  // white, as the background
    const uint64_t ck = cacheKey(key);
    // A tile already on disk needs neither the page nor a render: this is what makes a reopen instant.
    bool fromDisk = disk_ && !docId.empty() &&
                    disk_->get(docId, 's', ck, out.width, out.height, LP_PIXEL_NATIVE, out.pixels.data());
    if (!fromDisk) {
        lp_page* page = nullptr;
        lp_status loadStatus = LP_OK;
        {
            std::lock_guard<std::mutex> lock(slot->m);
            if (!slot->page && !slot->failed) {
                lp_load_options lo;
                lp_load_options_init(&lo);
                lo.text = 0;  // the render path never reads the page's text
                lo.cancel = cancel;
                if (progress) {
                    lo.progress = progressTrampoline;
                    lo.progress_user = &progress;
                }
                loadStatus = lp_page_load(doc, key.page, &lo, &slot->page);
                if (loadStatus != LP_OK && loadStatus != LP_ERR_CANCELLED) slot->failed = true;
            }
            page = slot->page;
        }
        if (loadStatus == LP_ERR_CANCELLED) return;  // the document is going away: drop the tile quietly
        if (page) {
            lp_render_params rp;
            lp_render_params_init(&rp);
            tileMatrix(spec.box, grid, key.tx, key.ty, tileSize_, rp.matrix);
            rp.background = 0xFFFFFFFFu;
            rp.threads = 1;
            rp.cancel = cancel;
            lp_bitmap bm{out.pixels.data(), out.width, out.height, size_t(out.width) * 4, LP_PIXEL_NATIVE};
            if (lp_page_render(page, &rp, &bm) == LP_ERR_CANCELLED) return;
        }
        if (disk_ && !docId.empty()) disk_->put(docId, 's', ck, out.width, out.height, LP_PIXEL_NATIVE, out.pixels);
    }
    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    {
        std::lock_guard<std::mutex> lock(m_);
        if (generation != generation_) return;
        auto cached = pageCache_.find(key.page);
        if (cached != pageCache_.end() && cached->second.slot == slot) {
            cached->second.bytes += int64_t(out.pixels.size());
            pageCacheBytes_ += int64_t(out.pixels.size());
        }
        done_.insert(key);
        completedBytes_ += out.pixels.size();
        completed_.push_back(std::move(out));
    }
    if (fromDisk) ++tilesFromDisk_;
    renderMicros_ += micros.count();
    ++rendered_;
    if (wake_) wake_();
}

}  // namespace lpr::canvas
