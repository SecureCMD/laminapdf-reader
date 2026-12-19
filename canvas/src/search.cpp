// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "search.h"

#include <algorithm>
#include <chrono>

#include "page_units.h"

namespace lpr::canvas {

namespace {

constexpr int kSnippetContext = 40;  // characters on each side
constexpr int kMaxMatches = 100000;  // a search for "e" in a large book stops here
constexpr auto kNotifyEvery = std::chrono::milliseconds(100);

}  // namespace

Search::Search(std::function<void()> changed) : changed_(std::move(changed)) {}

Search::~Search() {
    stop();
}

void Search::start(lp_document* doc, std::vector<lp_page_box> boxes, const std::string& query,
                   const lp_search_options& options, int fromPage) {
    stop();
    {
        std::lock_guard<std::mutex> lock(m_);
        active_ = true;
        done_ = false;
    }
    cancel_ = false;
    pagesSearched_ = 0;
    worker_ = std::thread([this, doc, boxes = std::move(boxes), query, options, fromPage]() mutable {
        run(doc, std::move(boxes), std::move(query), options, fromPage);
    });
}

void Search::stop() {
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(m_);
    matches_.clear();
    byPage_.clear();
    current_ = -1;
    done_ = false;
    active_ = false;
    pagesSearched_ = 0;
}

void Search::run(lp_document* doc, std::vector<lp_page_box> boxes, std::string query, lp_search_options options,
                 int fromPage) {
    const int n = int(boxes.size());
    const int from = n > 0 ? std::clamp(fromPage, 0, n - 1) : 0;
    auto flush = [this](std::vector<SearchMatch>& found) {
        std::lock_guard<std::mutex> lock(m_);
        for (auto& m : found) {
            byPage_[m.page].push_back(int(matches_.size()));
            matches_.push_back(std::move(m));
        }
        found.clear();
    };
    auto lastNotify = std::chrono::steady_clock::now();
    std::vector<SearchMatch> found;
    std::vector<lp_quad> quads;
    std::string snippet;
    int total = 0;
    for (int k = 0; k < n && !cancel_ && total < kMaxMatches; ++k) {
        const int p = (from + k) % n;
        lp_load_options lo;
        lp_load_options_init(&lo);
        lo.annotations = LP_ANNOTS_NONE;
        lp_page* page = nullptr;
        lp_text* text = nullptr;
        if (lp_page_load(doc, p, &lo, &page) == LP_OK && lp_page_text(page, &text) == LP_OK) {
            int start = 0, index = 0, count = 0;
            while (!cancel_ && total < kMaxMatches &&
                   lp_text_find(text, query.c_str(), &options, start, &index, &count)) {
                SearchMatch m;
                m.page = p;
                m.first = index;
                m.count = count;
                const size_t need = lp_text_snippet(text, index, count, kSnippetContext, nullptr, 0, nullptr, nullptr);
                snippet.assign(need + 1, '\0');
                lp_text_snippet(text, index, count, kSnippetContext, snippet.data(), snippet.size(), &m.offset,
                                &m.length);
                snippet.resize(need);
                m.snippet = snippet;
                const int lines = lp_text_selection(text, index, count, nullptr, 0);
                quads.resize(size_t(std::max(0, lines)));
                lp_text_selection(text, index, count, quads.data(), lines);
                for (const lp_quad& q : quads) m.rects.push_back(quadFraction(boxes[size_t(p)], q));
                found.push_back(std::move(m));
                ++total;
                start = index + std::max(1, count);
            }
        }
        if (text) lp_text_close(text);
        if (page) lp_page_close(page);
        pagesSearched_ = k + 1;
        const auto now = std::chrono::steady_clock::now();
        if (now - lastNotify >= kNotifyEvery) {  // new matches, or progress through the pages
            flush(found);
            lastNotify = now;
            if (changed_) changed_();
        }
    }
    if (cancel_) return;
    flush(found);
    {
        std::lock_guard<std::mutex> lock(m_);
        done_ = true;
    }
    if (changed_) changed_();
}

int Search::count() const {
    std::lock_guard<std::mutex> lock(m_);
    return int(matches_.size());
}

bool Search::done() const {
    std::lock_guard<std::mutex> lock(m_);
    return done_;
}

bool Search::active() const {
    std::lock_guard<std::mutex> lock(m_);
    return active_;
}

int Search::current() const {
    std::lock_guard<std::mutex> lock(m_);
    return current_;
}

void Search::setCurrent(int index) {
    std::lock_guard<std::mutex> lock(m_);
    if (index >= -1 && index < int(matches_.size())) current_ = index;
}

bool Search::get(int index, SearchMatch* out) const {
    std::lock_guard<std::mutex> lock(m_);
    if (index < 0 || index >= int(matches_.size())) return false;
    *out = matches_[size_t(index)];
    return true;
}

int Search::firstFrom(int page) const {
    std::lock_guard<std::mutex> lock(m_);
    if (byPage_.empty()) return -1;
    auto it = byPage_.lower_bound(page);
    if (it == byPage_.end()) it = byPage_.begin();
    return it->second.front();
}

void Search::onPage(int page, std::vector<std::pair<Rect, bool>>* out) const {
    out->clear();
    std::lock_guard<std::mutex> lock(m_);
    auto it = byPage_.find(page);
    if (it == byPage_.end()) return;
    for (int i : it->second)
        for (const Rect& r : matches_[size_t(i)].rects) out->push_back({r, i == current_});
}

}  // namespace lpr::canvas
