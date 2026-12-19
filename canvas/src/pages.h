// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Loads the pages on screen in the background, for what is read from them rather than drawn: links, comments
// and text. Drawing is the engine view's (lp_view), which loads pages of its own, or none when its disk cache
// has the tiles.
#pragma once

#include <laminapdf/laminapdf.h>

#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "comments.h"
#include "geometry.h"

namespace lpr::canvas {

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

class PageStore {
public:
    PageStore();
    ~PageStore();
    PageStore(const PageStore&) = delete;
    PageStore& operator=(const PageStore&) = delete;

    // Replaces the document (nullptr: none); waits for a page being loaded. Does not own the document.
    void setDocument(lp_document* doc, std::vector<PageSpec> pages);
    // The pages on screen, most important first: loaded in that order if they are not yet.
    void want(const std::vector<int>& pages);
    // Memory pressure: closes loaded pages other than keep.
    void trim(const std::unordered_set<int>& keep);
    int loaded() const;
    // Nothing waits to be loaded and nothing is being loaded (tests).
    bool idle() const;
    // The text of a page (the caller closes it), loading the page now if it is not loaded; null on failure.
    lp_text* pageText(int page);
    // The links of a page that has been loaded; false when it has not been loaded yet.
    bool links(int page, std::vector<PageLink>* out) const;
    // The comments of a page that has been loaded; false when it has not been loaded yet.
    bool comments(int page, std::vector<Comment>* out) const;

private:
    struct Slot {
        std::mutex m;
        lp_page* page = nullptr;
        bool failed = false;
        ~Slot() {
            if (page) lp_page_close(page);
        }
    };
    void worker();
    // Called with m_ held; a page dropped from the cache is moved to 'evicted', to be released unlocked.
    std::shared_ptr<Slot> slotFor(int index, std::shared_ptr<Slot>& evicted);
    // Loads a page into its slot and reads its links and comments; returns the slot (its page may be null).
    std::shared_ptr<Slot> load(int index, uint64_t generation);

    mutable std::mutex m_;
    std::condition_variable cv_, idle_;
    bool stop_ = false, busy_ = false;
    uint64_t generation_ = 0;
    lp_document* doc_ = nullptr;
    std::vector<PageSpec> pages_;
    std::vector<int> wanted_;
    struct Cached {
        std::shared_ptr<Slot> slot;
        uint64_t lastUse;
    };
    std::map<int, Cached> cache_;
    std::map<int, std::vector<PageLink>> links_;  // every page loaded since the document was set
    std::map<int, std::vector<Comment>> comments_;
    uint64_t useClock_ = 0;
    static constexpr size_t kPagesKept = 8;
    std::thread thread_;  // last: it starts in the constructor and uses everything above
};

}  // namespace lpr::canvas
