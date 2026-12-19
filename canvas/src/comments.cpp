// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "comments.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>

#include "page_units.h"

namespace lpr::canvas {

namespace {

constexpr auto kNotifyEvery = std::chrono::milliseconds(100);

bool listed(const lp_annot& a) {
    static const char* const kNot[] = {"Link",      "Widget", "Popup",  "PrinterMark", "TrapNet",
                                       "Watermark", "3D",     "Screen", "Movie",       "RichMedia"};
    for (const char* t : kNot)
        if (std::strcmp(a.type, t) == 0) return false;
    return (a.flags & (LP_ANNOT_HIDDEN | LP_ANNOT_NO_VIEW)) == 0;
}

uint32_t rgb(const float c[3]) {
    auto byte = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.f, 1.f) * 255)); };
    return byte(c[0]) << 16 | byte(c[1]) << 8 | byte(c[2]);
}

}  // namespace

std::string readableDate(const std::string& d) {
    std::string s = d.rfind("D:", 0) == 0 ? d.substr(2) : d;
    size_t digits = 0;
    while (digits < s.size() && digits < 14 && std::isdigit(static_cast<unsigned char>(s[digits]))) ++digits;
    if (digits < 8) return d;
    std::string out = s.substr(0, 4) + "-" + s.substr(4, 2) + "-" + s.substr(6, 2);
    if (digits >= 12) out += " " + s.substr(8, 2) + ":" + s.substr(10, 2);
    return out;
}

std::vector<Comment> pageComments(const lp_page* page, int index, const lp_page_box& box) {
    std::vector<Comment> out;
    lp_annots* annots = nullptr;
    if (!page || lp_page_annots(page, &annots) != LP_OK) return out;
    const int n = lp_annots_count(annots);
    std::vector<lp_annot> all(size_t(std::max(0, n)));
    for (int i = 0; i < n; ++i) {
        lp_annot_init(&all[size_t(i)]);
        lp_annots_get(annots, i, &all[size_t(i)]);
    }
    // The comment each annotation belongs to: itself, or the root of the replies it is part of.
    auto root = [&](int i) {
        for (int hops = 0; hops < n && all[size_t(i)].in_reply_to >= 0 && all[size_t(i)].in_reply_to < n; ++hops)
            i = all[size_t(i)].in_reply_to;
        return i;
    };
    std::vector<int> slot(size_t(std::max(0, n)), -1);
    for (int i = 0; i < n; ++i) {
        const lp_annot& a = all[size_t(i)];
        if (a.in_reply_to >= 0 || !listed(a)) continue;
        Comment c;
        c.page = index;
        c.type = a.type;
        c.author = a.author;
        c.subject = a.subject;
        c.contents = a.contents;
        c.date = readableDate(a.modified[0] ? a.modified : a.created);
        c.hasColor = a.has_color != 0;
        if (c.hasColor) c.color = rgb(a.color);
        const lp_quad q{a.x0, a.y0, a.x1, a.y0, a.x1, a.y1, a.x0, a.y1};
        c.area = quadFraction(box, q);
        slot[size_t(i)] = int(out.size());
        out.push_back(std::move(c));
    }
    for (int i = 0; i < n; ++i) {
        const lp_annot& a = all[size_t(i)];
        if (a.in_reply_to < 0 || a.reply_is_group) continue;
        const int r = root(i);
        if (r == i || slot[size_t(r)] < 0) continue;
        Comment& c = out[size_t(slot[size_t(r)])];
        if (a.state[0]) c.state = a.state;  // in drawing order: the last one set wins
        if (a.contents[0] || !a.state[0])
            c.replies.push_back({a.author, readableDate(a.modified[0] ? a.modified : a.created), a.contents});
    }
    lp_annots_close(annots);
    return out;
}

Comments::Comments(std::function<void()> changed) : changed_(std::move(changed)) {}

Comments::~Comments() {
    stop();
}

void Comments::start(lp_document* doc, std::vector<lp_page_box> boxes, uint64_t generation) {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (active_ && generation_ == generation) return;
    }
    stop();
    {
        std::lock_guard<std::mutex> lock(m_);
        active_ = true;
        done_ = false;
        generation_ = generation;
    }
    cancel_ = false;
    pagesScanned_ = 0;
    worker_ = std::thread([this, doc, boxes = std::move(boxes)]() mutable { run(doc, std::move(boxes)); });
}

void Comments::stop() {
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(m_);
    comments_.clear();
    active_ = done_ = false;
    pagesScanned_ = 0;
}

void Comments::run(lp_document* doc, std::vector<lp_page_box> boxes) {
    auto lastNotify = std::chrono::steady_clock::now();
    std::vector<Comment> found;
    auto flush = [&] {
        std::lock_guard<std::mutex> lock(m_);
        for (auto& c : found) comments_.push_back(std::move(c));
        found.clear();
    };
    for (size_t p = 0; p < boxes.size() && !cancel_; ++p) {
        lp_load_options lo;
        lp_load_options_init(&lo);
        lo.text = 0;
        lp_page* page = nullptr;
        if (lp_page_load(doc, int(p), &lo, &page) == LP_OK) {
            for (auto& c : pageComments(page, int(p), boxes[p])) found.push_back(std::move(c));
        }
        if (page) lp_page_close(page);
        pagesScanned_ = int(p) + 1;
        const auto now = std::chrono::steady_clock::now();
        if (now - lastNotify >= kNotifyEvery) {
            flush();
            lastNotify = now;
            if (changed_) changed_();
        }
    }
    if (cancel_) return;
    flush();
    {
        std::lock_guard<std::mutex> lock(m_);
        done_ = true;
    }
    if (changed_) changed_();
}

int Comments::count() const {
    std::lock_guard<std::mutex> lock(m_);
    return int(comments_.size());
}

bool Comments::done() const {
    std::lock_guard<std::mutex> lock(m_);
    return done_;
}

bool Comments::active() const {
    std::lock_guard<std::mutex> lock(m_);
    return active_;
}

bool Comments::get(int index, Comment* out) const {
    std::lock_guard<std::mutex> lock(m_);
    if (index < 0 || size_t(index) >= comments_.size()) return false;
    *out = comments_[size_t(index)];
    return true;
}

}  // namespace lpr::canvas
