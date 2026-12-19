// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <laminapdf/laminapdf.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "geometry.h"

namespace lpr::canvas {

struct CommentReply {
    std::string author, date, contents;
};

// A comment as a reader lists it: a note or a markup annotation, with the replies made to it.
struct Comment {
    int page = -1;
    std::string type;  // "Text", "Highlight", "FreeText", …
    std::string author, subject, date, contents;
    std::string state;  // the last review state set by a reply: "Accepted", "Completed", …
    bool hasColor = false;
    uint32_t color = 0;  // 0xRRGGBB
    Rect area;           // fractions of the displayed page
    std::vector<CommentReply> replies;
};

// The comments of a loaded page, in drawing order. Links, form fields, popups and hidden annotations are left
// out; replies go with the comment they answer, review states become its state.
std::vector<Comment> pageComments(const lp_page* page, int index, const lp_page_box& box);

// "D:20240131120000+01'00'" as "2024-01-31 12:00"; what cannot be read is returned as it is.
std::string readableDate(const std::string& pdfDate);

// Collects the comments of a whole document on a worker thread, page by page in order.
class Comments {
public:
    // changed: comments were added or the collection ended; called on the worker thread.
    explicit Comments(std::function<void()> changed);
    ~Comments();
    Comments(const Comments&) = delete;
    Comments& operator=(const Comments&) = delete;

    // Starts collecting, unless it already has for this document generation.
    void start(lp_document* doc, std::vector<lp_page_box> boxes, uint64_t generation);
    // Stops and forgets (joins the worker).
    void stop();

    int count() const;
    bool done() const;
    bool active() const;
    int pagesScanned() const { return pagesScanned_.load(); }
    bool get(int index, Comment* out) const;

private:
    void run(lp_document* doc, std::vector<lp_page_box> boxes);

    std::function<void()> changed_;
    mutable std::mutex m_;
    std::vector<Comment> comments_;
    bool active_ = false, done_ = false;
    uint64_t generation_ = 0;
    std::atomic<bool> cancel_{false};
    std::atomic<int> pagesScanned_{0};
    std::thread worker_;
};

}  // namespace lpr::canvas
