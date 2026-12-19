// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <laminapdf/laminapdf.h>

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "geometry.h"

namespace lpr::canvas {

struct SearchMatch {
    int page = 0;
    int first = 0, count = 0;    // characters of the page's text
    std::string snippet;         // the line around the match
    int offset = 0, length = 0;  // the match in the snippet, bytes
    std::vector<Rect> rects;     // fractions of the displayed page, one per line
};

// Finds text in a whole document on a worker thread, page by page from a starting page to the end and then
// from the first page round to it, and keeps the matches in that order.
class Search {
public:
    // changed: matches were added or the search ended; called on the worker thread.
    explicit Search(std::function<void()> changed);
    ~Search();
    Search(const Search&) = delete;
    Search& operator=(const Search&) = delete;

    // Replaces any search. The document must stay open until stop() returns.
    void start(lp_document* doc, std::vector<lp_page_box> boxes, const std::string& query,
               const lp_search_options& options, int fromPage);
    // Ends the worker (waits for it) and forgets the matches.
    void stop();

    int count() const;
    bool done() const;
    bool active() const;
    int pagesSearched() const { return pagesSearched_.load(); }
    int current() const;
    // -1 for none; out of range is ignored.
    void setCurrent(int index);
    bool get(int index, SearchMatch* out) const;
    // The first match at or after page (wrapping round); -1 when there is none yet.
    int firstFrom(int page) const;
    // The matches on a page: their rectangles, each with whether it belongs to the current match.
    void onPage(int page, std::vector<std::pair<Rect, bool>>* out) const;

private:
    void run(lp_document* doc, std::vector<lp_page_box> boxes, std::string query, lp_search_options options,
             int fromPage);

    std::function<void()> changed_;
    mutable std::mutex m_;
    std::vector<SearchMatch> matches_;        // in search order
    std::map<int, std::vector<int>> byPage_;  // page -> indices in matches_
    int current_ = -1;
    bool done_ = false, active_ = false;
    std::atomic<bool> cancel_{false};
    std::atomic<int> pagesSearched_{0};
    std::thread worker_;
};

}  // namespace lpr::canvas
