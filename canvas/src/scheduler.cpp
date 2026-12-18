// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "scheduler.h"

#include <algorithm>
#include <chrono>

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace lpr::canvas {

Scheduler::Scheduler(int threads, int tileSize, std::function<void()> wake)
    : tileSize_(tileSize), wake_(std::move(wake)) {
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

void Scheduler::setDocument(lp_document* doc, std::vector<PageSpec> pages) {
    std::unique_lock<std::mutex> lock(m_);
    ++generation_;
    queue_.clear();
    queueHead_ = 0;
    idle_.wait(lock, [this] { return inFlight_.empty(); });
    done_.clear();
    completed_.clear();
    std::map<int, CachedPage> oldPages;
    oldPages.swap(pageCache_);  // closed below, after the lock is released
    lock.unlock();
    oldPages.clear();
    lock.lock();
    doc_ = doc;
    pages_ = std::move(pages);
    rendered_ = 0;
    renderMicros_ = 0;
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
        for (auto it = stale; it != completed_.end(); ++it) done_.erase(it->key);
        completed_.erase(stale, completed_.end());
    }
    cv_.notify_all();
}

void Scheduler::takeCompleted(std::vector<RenderedTile>& out, size_t max) {
    std::lock_guard<std::mutex> lock(m_);
    const size_t n = std::min(max, completed_.size());
    for (size_t i = 0; i < n; ++i) {
        done_.erase(completed_[i].key);
        out.push_back(std::move(completed_[i]));
    }
    completed_.erase(completed_.begin(), completed_.begin() + long(n));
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

std::shared_ptr<Scheduler::PageSlot> Scheduler::slotFor(int index, std::shared_ptr<PageSlot>& evicted) {
    auto it = pageCache_.find(index);
    if (it != pageCache_.end()) {
        it->second.lastUse = ++useClock_;
        return it->second.slot;
    }
    if (pageCache_.size() >= kPagesKept) {
        auto oldest = std::min_element(pageCache_.begin(), pageCache_.end(), [](const auto& a, const auto& b) {
            return a.second.lastUse < b.second.lastUse;
        });
        evicted = std::move(oldest->second.slot);  // closing a page takes time: not under the lock
        pageCache_.erase(oldest);
    }
    auto slot = std::make_shared<PageSlot>();
    pageCache_[index] = {slot, ++useClock_};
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
            cv_.wait(lock, [this] { return stop_ || queueHead_ < queue_.size(); });
            if (stop_) return;
            key = queue_[queueHead_++];
            inFlight_.insert(key);
            generation = generation_;
        }
        ++rendering_;
        render(key, generation);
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

void Scheduler::render(const TileKey& key, uint64_t generation) {
    const auto start = std::chrono::steady_clock::now();
    std::shared_ptr<PageSlot> slot, evicted;
    lp_document* doc;
    PageSpec spec;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (generation != generation_ || !doc_ || key.page < 0 || size_t(key.page) >= pages_.size()) return;
        slot = slotFor(key.page, evicted);
        doc = doc_;
        spec = pages_[size_t(key.page)];
    }
    evicted.reset();
    lp_page* page;
    {
        std::lock_guard<std::mutex> lock(slot->m);
        if (!slot->page && !slot->failed) {
            lp_load_options lo;
            lp_load_options_init(&lo);
            if (lp_page_load(doc, key.page, &lo, &slot->page) != LP_OK) slot->failed = true;
        }
        page = slot->page;
    }

    const PageGrid grid = pageGrid(spec.box, spec.width, spec.height, key.level, tileSize_);
    RenderedTile out;
    out.key = key;
    canvas::tileSize(grid, key.tx, key.ty, tileSize_, &out.width, &out.height);
    if (out.width <= 0 || out.height <= 0) return;
    out.pixels.assign(size_t(out.width) * size_t(out.height) * 4, 0xFF);  // white, as the background
    if (page) {
        lp_render_params rp;
        lp_render_params_init(&rp);
        tileMatrix(spec.box, grid, key.tx, key.ty, tileSize_, rp.matrix);
        rp.background = 0xFFFFFFFFu;
        rp.threads = 1;
        lp_bitmap bm{out.pixels.data(), out.width, out.height, size_t(out.width) * 4, LP_PIXEL_NATIVE};
        lp_page_render(page, &rp, &bm);
    }
    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    {
        std::lock_guard<std::mutex> lock(m_);
        if (generation != generation_) return;
        done_.insert(key);
        completed_.push_back(std::move(out));
    }
    renderMicros_ += micros.count();
    ++rendered_;
    if (wake_) wake_();
}

}  // namespace lpr::canvas
