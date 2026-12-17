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
    rects_.clear();
    double maxW = 0;
    for (double w : widths) maxW = std::max(maxW, w);
    width_ = maxW + 2 * kGap;
    double y = kGap;
    for (size_t i = 0; i < widths.size(); ++i) {
        rects_.push_back({kGap + (maxW - widths[i]) / 2, y, widths[i], heights[i]});
        y += heights[i] + kGap;
    }
    height_ = rects_.empty() ? 0 : y;
}

void Layout::pagesIn(double y0, double y1, int* first, int* last) const {
    auto lo =
        std::lower_bound(rects_.begin(), rects_.end(), y0, [](const Rect& r, double v) { return r.bottom() <= v; });
    auto hi = std::lower_bound(rects_.begin(), rects_.end(), y1, [](const Rect& r, double v) { return r.y < v; });
    *first = int(lo - rects_.begin());
    *last = int(hi - rects_.begin()) - 1;
}

}  // namespace lpr::canvas
