// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pages.h"

#include "page_units.h"

#include <algorithm>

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

PageStore::PageStore() : thread_([this] { worker(); }) {}

PageStore::~PageStore() {
    {
        std::lock_guard<std::mutex> lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void PageStore::setDocument(lp_document* doc, std::vector<PageSpec> pages) {
    std::unique_lock<std::mutex> lock(m_);
    ++generation_;
    wanted_.clear();
    idle_.wait(lock, [this] { return !busy_; });
    std::map<int, Cached> old;
    old.swap(cache_);  // closed below, after the lock is released
    lock.unlock();
    old.clear();
    lock.lock();
    doc_ = doc;
    pages_ = std::move(pages);
    links_.clear();
    comments_.clear();
}

void PageStore::want(const std::vector<int>& pages) {
    {
        std::lock_guard<std::mutex> lock(m_);
        wanted_.clear();
        for (int p : pages)
            if (!links_.count(p) && p >= 0 && size_t(p) < pages_.size()) wanted_.push_back(p);
        if (wanted_.empty()) return;
    }
    cv_.notify_all();
}

void PageStore::trim(const std::unordered_set<int>& keep) {
    std::map<int, Cached> closed;  // closing pages takes time: after the lock is released
    std::lock_guard<std::mutex> lock(m_);
    for (auto it = cache_.begin(); it != cache_.end();) {
        if (keep.count(it->first)) {
            ++it;
        } else {
            closed.insert(*it);
            it = cache_.erase(it);
        }
    }
}

int PageStore::loaded() const {
    std::lock_guard<std::mutex> lock(m_);
    return int(cache_.size());
}

bool PageStore::idle() const {
    std::lock_guard<std::mutex> lock(m_);
    return !busy_ && wanted_.empty();
}

std::shared_ptr<PageStore::Slot> PageStore::slotFor(int index, std::shared_ptr<Slot>& evicted) {
    auto it = cache_.find(index);
    if (it != cache_.end()) {
        it->second.lastUse = ++useClock_;
        return it->second.slot;
    }
    if (cache_.size() >= kPagesKept) {
        auto oldest = std::min_element(cache_.begin(), cache_.end(), [](const auto& a, const auto& b) {
            return a.second.lastUse < b.second.lastUse;
        });
        evicted = std::move(oldest->second.slot);  // closing a page takes time: not under the lock
        cache_.erase(oldest);
    }
    auto slot = std::make_shared<Slot>();
    cache_[index] = {slot, ++useClock_};
    return slot;
}

void PageStore::worker() {
#if defined(__linux__)
    // Below the UI and compositor threads.
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
#endif
    for (;;) {
        int index;
        uint64_t generation;
        {
            std::unique_lock<std::mutex> lock(m_);
            cv_.wait(lock, [this] { return stop_ || !wanted_.empty(); });
            if (stop_) return;
            index = wanted_.front();
            wanted_.erase(wanted_.begin());
            if (links_.count(index)) continue;
            busy_ = true;
            generation = generation_;
        }
        load(index, generation);
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_ = false;
        }
        idle_.notify_all();
    }
}

std::shared_ptr<PageStore::Slot> PageStore::load(int index, uint64_t generation) {
    std::shared_ptr<Slot> slot, evicted;
    lp_document* doc;
    PageSpec spec;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (generation != generation_ || !doc_ || index < 0 || size_t(index) >= pages_.size()) return nullptr;
        slot = slotFor(index, evicted);
        doc = doc_;
        spec = pages_[size_t(index)];
    }
    evicted.reset();
    bool loaded = false;
    lp_page* page;
    {
        std::lock_guard<std::mutex> lock(slot->m);
        if (!slot->page && !slot->failed) {
            lp_load_options lo;
            lp_load_options_init(&lo);
            if (lp_page_load(doc, index, &lo, &slot->page) != LP_OK) slot->failed = true;
            loaded = slot->page != nullptr;
        }
        page = slot->page;
    }
    if (loaded) {
        std::vector<PageLink> links;
        std::vector<Comment> notes;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (generation != generation_) return slot;
            links = pageLinks(doc, page, spec.box, pages_);
        }
        notes = pageComments(page, index, spec.box);
        std::lock_guard<std::mutex> lock(m_);
        if (generation == generation_) {
            links_[index] = std::move(links);
            comments_[index] = std::move(notes);
        }
    }
    return slot;
}

lp_text* PageStore::pageText(int page) {
    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(m_);
        generation = generation_;
    }
    std::shared_ptr<Slot> slot = load(page, generation);
    if (!slot) return nullptr;
    std::lock_guard<std::mutex> lock(slot->m);
    lp_text* text = nullptr;
    // A loaded page is immutable: its text can be taken while it is read elsewhere.
    if (slot->page && lp_page_text(slot->page, &text) != LP_OK) text = nullptr;
    return text;
}

bool PageStore::comments(int page, std::vector<Comment>* out) const {
    std::lock_guard<std::mutex> lock(m_);
    auto it = comments_.find(page);
    if (it == comments_.end()) return false;
    *out = it->second;
    return true;
}

bool PageStore::links(int page, std::vector<PageLink>* out) const {
    std::lock_guard<std::mutex> lock(m_);
    auto it = links_.find(page);
    if (it == links_.end()) return false;
    *out = it->second;
    return true;
}

}  // namespace lpr::canvas
