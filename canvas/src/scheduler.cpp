// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "scheduler.h"

#include "page_units.h"

#include <algorithm>
#include <chrono>

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace lpr::canvas {

namespace {

// The links of a loaded page, resolved: named destinations become pages, areas fractions of the page.
std::vector<PageLink> pageLinks(lp_document* doc, lp_page* page, const lp_page_box& box,
                                const std::vector<PageSpec>& pages) {
    std::vector<PageLink> out;
    lp_links* links = nullptr;
    if (lp_page_links(page, &links) != LP_OK || !links) return out;
    const int n = lp_links_count(links);
    std::vector<lp_quad> quads;
    for (int i = 0; i < n; ++i) {
        lp_link l;
        lp_link_init(&l);
        lp_action a;
        lp_action_init(&a);
        if (lp_links_get(links, i, &l) != LP_OK || lp_links_action(links, i, &a) != LP_OK) continue;
        PageLink pl;
        pl.kind = a.kind;
        if (a.kind == LP_ACTION_GOTO && a.page < 0 && a.name) {
            lp_action d;
            lp_action_init(&d);
            if (lp_document_find_dest(doc, a.name, &d) == LP_OK) a = d;
        }
        if (a.kind == LP_ACTION_GOTO) {
            if (a.page < 0 || size_t(a.page) >= pages.size()) continue;
            pl.page = a.page;
            pl.y = targetY(pages[size_t(a.page)].box, a);
        } else if (a.kind == LP_ACTION_URI) {
            if (!a.uri) continue;
            pl.uri = a.uri;
        } else if (a.kind == LP_ACTION_NAMED) {
            if (!a.name) continue;
            pl.name = a.name;
        } else {
            continue;  // other documents, launching files and scripts are not followed
        }
        if (l.quad_count > 0) {
            quads.resize(size_t(l.quad_count));
            const int q = lp_links_quads(links, i, quads.data(), l.quad_count);
            for (int k = 0; k < std::min(q, l.quad_count); ++k) pl.areas.push_back(quadFraction(box, quads[size_t(k)]));
        } else {
            const lp_quad q{l.x0, l.y0, l.x1, l.y0, l.x1, l.y1, l.x0, l.y1};
            pl.areas.push_back(quadFraction(box, q));
        }
        out.push_back(std::move(pl));
    }
    lp_links_close(links);
    return out;
}

}  // namespace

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

void Scheduler::refresh() {
    {
        std::lock_guard<std::mutex> lock(m_);
        ++content_;
        // Tiles finished or drawing with the old state are dropped; asked for again, they are drawn anew.
        done_.clear();
        completed_.clear();
        completedBytes_ = 0;
    }
    cv_.notify_all();
}

void Scheduler::setDocument(lp_document* doc, std::vector<PageSpec> pages, lp_layers* layers) {
    std::unique_lock<std::mutex> lock(m_);
    ++generation_;
    queue_.clear();
    queueHead_ = 0;
    idle_.wait(lock, [this] { return inFlight_.empty(); });
    done_.clear();
    completed_.clear();
    completedBytes_ = 0;
    std::map<int, CachedPage> oldPages;
    oldPages.swap(pageCache_);  // closed below, after the lock is released
    lock.unlock();
    oldPages.clear();
    lock.lock();
    doc_ = doc;
    layers_ = layers;
    pages_ = std::move(pages);
    links_.clear();
    comments_.clear();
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
            // Finished tiles wait for upload in memory: past the limit, wait until the screen takes some.
            cv_.wait(lock,
                     [this] { return stop_ || (queueHead_ < queue_.size() && completedBytes_ < kCompletedLimit); });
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

lp_text* Scheduler::pageText(int page) {
    std::shared_ptr<PageSlot> slot;
    {
        std::lock_guard<std::mutex> lock(m_);
        auto it = pageCache_.find(page);
        if (it == pageCache_.end()) return nullptr;
        slot = it->second.slot;
    }
    std::lock_guard<std::mutex> lock(slot->m);
    lp_text* text = nullptr;
    // A loaded page is immutable: its text can be taken while workers draw it.
    if (slot->page && lp_page_text(slot->page, &text) != LP_OK) text = nullptr;
    return text;
}

bool Scheduler::comments(int page, std::vector<Comment>* out) const {
    std::lock_guard<std::mutex> lock(m_);
    auto it = comments_.find(page);
    if (it == comments_.end()) return false;
    *out = it->second;
    return true;
}

bool Scheduler::links(int page, std::vector<PageLink>* out) const {
    std::lock_guard<std::mutex> lock(m_);
    auto it = links_.find(page);
    if (it == links_.end()) return false;
    *out = it->second;
    return true;
}

void Scheduler::render(const TileKey& key, uint64_t generation) {
    const auto start = std::chrono::steady_clock::now();
    std::shared_ptr<PageSlot> slot, evicted;
    lp_document* doc;
    lp_layers* layers;
    uint64_t content;
    PageSpec spec;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (generation != generation_ || !doc_ || key.page < 0 || size_t(key.page) >= pages_.size()) return;
        slot = slotFor(key.page, evicted);
        doc = doc_;
        layers = layers_;
        content = content_;
        spec = pages_[size_t(key.page)];
    }
    evicted.reset();
    lp_page* page;
    bool loaded = false;
    {
        std::lock_guard<std::mutex> lock(slot->m);
        if (!slot->page && !slot->failed) {
            lp_load_options lo;
            lp_load_options_init(&lo);
            if (lp_page_load(doc, key.page, &lo, &slot->page) != LP_OK) slot->failed = true;
            loaded = slot->page != nullptr;
        }
        page = slot->page;
    }
    if (loaded) {
        std::vector<PageLink> links = pageLinks(doc, page, spec.box, pages_);
        std::vector<Comment> comments = pageComments(page, key.page, spec.box);
        std::lock_guard<std::mutex> lock(m_);
        if (generation == generation_) {
            links_[key.page] = std::move(links);
            comments_[key.page] = std::move(comments);
        }
    }

    const PageGrid grid = pageGrid(spec.box, spec.width, spec.height, key.level, tileSize_);
    RenderedTile out;
    out.key = key;
    out.content = content;
    canvas::tileSize(grid, key.tx, key.ty, tileSize_, &out.width, &out.height);
    if (out.width <= 0 || out.height <= 0) return;
    out.pixels.assign(size_t(out.width) * size_t(out.height) * 4, 0xFF);  // white, as the background
    if (page) {
        lp_render_params rp;
        lp_render_params_init(&rp);
        tileMatrix(spec.box, grid, key.tx, key.ty, tileSize_, rp.matrix);
        rp.background = 0xFFFFFFFFu;
        rp.threads = 1;
        rp.layers = layers;
        lp_bitmap bm{out.pixels.data(), out.width, out.height, size_t(out.width) * 4, LP_PIXEL_NATIVE};
        lp_page_render(page, &rp, &bm);
    }
    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    {
        std::lock_guard<std::mutex> lock(m_);
        if (generation != generation_ || content != content_) return;  // drawn with an older state
        done_.insert(key);
        completedBytes_ += out.pixels.size();
        completed_.push_back(std::move(out));
    }
    renderMicros_ += micros.count();
    ++rendered_;
    if (wake_) wake_();
}

}  // namespace lpr::canvas
