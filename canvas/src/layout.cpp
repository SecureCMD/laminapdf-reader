// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "layout.h"

#include <algorithm>

namespace lpr::canvas {

void Layout::set(std::vector<double> widths, std::vector<double> heights, const LayoutOptions& options) {
    options_ = options;
    const int n = int(std::min(widths.size(), heights.size()));
    rects_.assign(size_t(n), Rect{});
    spreads_.clear();
    spreadOf_.assign(size_t(n), 0);
    maxPageW_ = 0;
    double maxH = 0;
    for (int i = 0; i < n; ++i) {
        maxPageW_ = std::max(maxPageW_, widths[size_t(i)]);
        maxH = std::max(maxH, heights[size_t(i)]);
    }

    // Spreads in page order. With pairs, 'left' tells which side each page takes.
    std::vector<bool> left(size_t(n), false);
    const bool rtl = options.rightToLeft;
    for (int i = 0; i < n;) {
        Spread sp;
        sp.first = i;
        const bool alone = !options.spreads || (options.coverAlone && i == 0) || i + 1 >= n;
        sp.last = alone ? i : i + 1;
        if (options.spreads) {
            // The earlier page of a pair is on the left, or on the right reading right to left; a cover alone
            // sits where a later page would (a book's right-hand page), a last page alone where an earlier one.
            const bool cover = options.coverAlone && i == 0;
            left[size_t(i)] = cover ? rtl : !rtl;
            if (!alone) left[size_t(i + 1)] = rtl;
        }
        for (int k = sp.first; k <= sp.last; ++k) spreadOf_[size_t(k)] = int(spreads_.size());
        spreads_.push_back(sp);
        i = sp.last + 1;
    }

    const double g = kSpineGap;
    if (!options.horizontal) {
        // Down the page. Pairs meet at one spine, so that every spread lines up.
        double leftMax = 0, rightMax = 0;
        for (int i = 0; i < n; ++i) {
            double& side = left[size_t(i)] ? leftMax : rightMax;
            side = std::max(side, widths[size_t(i)]);
        }
        width_ = options.spreads ? leftMax + g + rightMax + 2 * kGap : maxPageW_ + 2 * kGap;
        const double spine = kGap + leftMax + g / 2;
        double y = kGap;
        for (Spread& sp : spreads_) {
            double rowH = 0;
            for (int k = sp.first; k <= sp.last; ++k) rowH = std::max(rowH, heights[size_t(k)]);
            for (int k = sp.first; k <= sp.last; ++k) {
                const double w = widths[size_t(k)], h = heights[size_t(k)];
                double x;
                if (!options.spreads)
                    x = kGap + (maxPageW_ - w) / 2;
                else
                    x = left[size_t(k)] ? spine - g / 2 - w : spine + g / 2;
                rects_[size_t(k)] = {x, y + (rowH - h) / 2, w, h};
            }
            y += rowH + kGap;
        }
        height_ = n > 0 ? y : 0;
    } else {
        // Across: spreads side by side, earlier ones on the right when reading right to left.
        double x = kGap;
        const int count = int(spreads_.size());
        for (int j = 0; j < count; ++j) {
            Spread& sp = spreads_[size_t(rtl ? count - 1 - j : j)];
            // Left page first, then the right one.
            int order[2] = {sp.first, sp.last};
            if (sp.last != sp.first && !left[size_t(sp.first)]) std::swap(order[0], order[1]);
            const int pages = sp.last == sp.first ? 1 : 2;
            for (int k = 0; k < pages; ++k) {
                const int p = order[k];
                const double w = widths[size_t(p)], h = heights[size_t(p)];
                rects_[size_t(p)] = {x, kGap + (maxH - h) / 2, w, h};
                x += w + (k + 1 < pages ? g : 0);
            }
            x += kGap;
        }
        width_ = n > 0 ? x : 0;
        height_ = n > 0 ? maxH + 2 * kGap : 0;
    }
    for (Spread& sp : spreads_) {
        Rect r = rects_[size_t(sp.first)];
        for (int k = sp.first + 1; k <= sp.last; ++k) {
            const Rect& o = rects_[size_t(k)];
            const double x0 = std::min(r.x, o.x), y0 = std::min(r.y, o.y);
            const double x1 = std::max(r.right(), o.right()), y1 = std::max(r.bottom(), o.bottom());
            r = {x0, y0, x1 - x0, y1 - y0};
        }
        sp.rect = r;
    }
}

void Layout::pagesIn(const Rect& a, int* first, int* last) const {
    *first = 0;
    *last = -1;
    const int n = int(spreads_.size());
    if (n == 0) return;
    // Spreads are ordered along the flow: down, across to the right, or across to the left.
    auto firstWhere = [n](auto pred) {
        int lo = 0, hi = n;
        while (lo < hi) {
            const int mid = (lo + hi) / 2;
            if (pred(mid))
                hi = mid;
            else
                lo = mid + 1;
        }
        return lo;
    };
    int s0, s1;
    if (!options_.horizontal) {
        s0 = firstWhere([&](int s) { return spread(s).bottom() > a.y; });
        s1 = firstWhere([&](int s) { return spread(s).y >= a.bottom(); }) - 1;
    } else if (!options_.rightToLeft) {
        s0 = firstWhere([&](int s) { return spread(s).right() > a.x; });
        s1 = firstWhere([&](int s) { return spread(s).x >= a.right(); }) - 1;
    } else {
        s0 = firstWhere([&](int s) { return spread(s).x < a.right(); });
        s1 = firstWhere([&](int s) { return spread(s).right() <= a.x; }) - 1;
    }
    if (s0 > s1 || s0 >= n || s1 < 0) {
        *first = spreadFirst(std::clamp(s0, 0, n - 1));  // where the area would be
        *last = *first - 1;
        return;
    }
    *first = spreadFirst(s0);
    *last = spreadLast(s1);
}

}  // namespace lpr::canvas
