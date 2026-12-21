// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "layout.h"

#include <algorithm>

namespace lpr::canvas {

void Layout::set(std::vector<double> widths, std::vector<double> heights) {
    widths_ = std::move(widths);
    heights_ = std::move(heights);
    recompute();
}

void Layout::setSpread(bool on) {
    if (spread_ == on) return;
    spread_ = on;
    recompute();
}

void Layout::recompute() {
    rects_.clear();
    const int n = int(widths_.size());
    rects_.resize(size_t(n));
    double y = kGap;
    if (!spread_) {
        double maxW = 0;
        for (double w : widths_) maxW = std::max(maxW, w);
        width_ = maxW + 2 * kGap;
        for (int i = 0; i < n; ++i) {
            rects_[size_t(i)] = {kGap + (maxW - widths_[size_t(i)]) / 2, y, widths_[size_t(i)], heights_[size_t(i)]};
            y += heights_[size_t(i)] + kGap;
        }
        height_ = n ? y : 0;
        return;
    }
    // The widest slot sets the document width; every slot is centred horizontally on it.
    const int slots = slotCount();
    double maxSlotW = 0;
    for (int s = 0; s < slots; ++s) {
        int f, l;
        slotRange(s, &f, &l);
        double w = double(l - f) * kGap;
        for (int i = f; i <= l; ++i) w += widths_[size_t(i)];
        maxSlotW = std::max(maxSlotW, w);
    }
    width_ = maxSlotW + 2 * kGap;
    for (int s = 0; s < slots; ++s) {
        int f, l;
        slotRange(s, &f, &l);
        double slotW = double(l - f) * kGap, slotH = 0;
        for (int i = f; i <= l; ++i) {
            slotW += widths_[size_t(i)];
            slotH = std::max(slotH, heights_[size_t(i)]);
        }
        double x = kGap + (maxSlotW - slotW) / 2;
        for (int i = f; i <= l; ++i) {
            const double w = widths_[size_t(i)], h = heights_[size_t(i)];
            rects_[size_t(i)] = {x, y + (slotH - h) / 2, w, h};
            x += w + kGap;
        }
        y += slotH + kGap;
    }
    height_ = slots ? y : 0;
}

int Layout::slotCount() const {
    const int n = int(rects_.size());
    if (!spread_) return n;
    return n == 0 ? 0 : 1 + n / 2;  // the cover, then pairs (1, 2), (3, 4), ...
}

int Layout::slotOf(int page) const {
    if (!spread_ || page <= 0) return page;
    return (page + 1) / 2;
}

void Layout::slotRange(int slot, int* first, int* last) const {
    const int n = int(rects_.size());
    if (!spread_) {
        *first = slot;
        *last = slot >= 0 && slot < n ? slot : slot - 1;
        return;
    }
    if (slot == 0) {
        *first = 0;
        *last = n > 0 ? 0 : -1;
        return;
    }
    *first = 2 * slot - 1;
    *last = std::min(2 * slot, n - 1);
    if (slot < 0 || *first >= n) {
        *first = 0;
        *last = -1;
    }
}

Rect Layout::slotRect(int page) const {
    if (rects_.empty()) return {0, 0, 0, 0};
    if (!spread_) return rects_[size_t(std::clamp(page, 0, int(rects_.size()) - 1))];
    int first, last;
    slotRange(slotOf(page), &first, &last);
    if (first > last) return {0, 0, 0, 0};
    Rect r = rects_[size_t(first)];
    for (int i = first + 1; i <= last; ++i) {
        const Rect& p = rects_[size_t(i)];
        const double x0 = std::min(r.x, p.x), y0 = std::min(r.y, p.y);
        const double x1 = std::max(r.right(), p.right()), y1 = std::max(r.bottom(), p.bottom());
        r = {x0, y0, x1 - x0, y1 - y0};
    }
    return r;
}

void Layout::pagesIn(double y0, double y1, int* first, int* last) const {
    // Pages are ordered top to bottom in both layouts (a slot's pages do not overlap the next slot).
    auto lo =
        std::lower_bound(rects_.begin(), rects_.end(), y0, [](const Rect& r, double v) { return r.bottom() <= v; });
    auto hi = std::lower_bound(rects_.begin(), rects_.end(), y1, [](const Rect& r, double v) { return r.y < v; });
    *first = int(lo - rects_.begin());
    *last = int(hi - rects_.begin()) - 1;
}

}  // namespace lpr::canvas
