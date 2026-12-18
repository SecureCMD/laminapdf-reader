// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Where every page sits in document space (points). Pages are grouped in spreads: one page each, or two
// side by side (the first page alone when the cover stands alone). Spreads follow each other down
// (vertical flow) or across (horizontal flow); right to left puts the earlier page of a pair on the right
// and, across, the earlier spreads on the right.
#pragma once

#include <vector>

#include "geometry.h"

namespace lpr::canvas {

struct LayoutOptions {
    bool horizontal = false;  // spreads side by side instead of one below the other
    bool spreads = false;     // two pages side by side
    bool coverAlone = true;   // with spreads: the first page alone, as a book's cover
    bool rightToLeft = false;
};

class Layout {
public:
    static constexpr double kGap = 12.0;      // points between spreads and around the document
    static constexpr double kSpineGap = 2.0;  // points between the two pages of a spread

    void set(std::vector<double> widths, std::vector<double> heights, const LayoutOptions& options = {});
    const LayoutOptions& options() const { return options_; }
    bool horizontal() const { return options_.horizontal; }
    bool rightToLeft() const { return options_.rightToLeft; }

    int count() const { return int(rects_.size()); }
    const Rect& page(int i) const { return rects_[size_t(i)]; }
    double width() const { return width_; }    // including the outer gaps
    double height() const { return height_; }  // including the outer gaps
    double maxPageWidth() const { return maxPageW_; }

    int spreadCount() const { return int(spreads_.size()); }
    int spreadOf(int page) const { return spreadOf_[size_t(page)]; }
    const Rect& spread(int s) const { return spreads_[size_t(s)].rect; }
    int spreadFirst(int s) const { return spreads_[size_t(s)].first; }
    int spreadLast(int s) const { return spreads_[size_t(s)].last; }

    // First and last page of the spreads that intersect the area, in page order; first > last when none.
    void pagesIn(const Rect& area, int* first, int* last) const;

private:
    struct Spread {
        int first = 0, last = 0;
        Rect rect;
    };
    LayoutOptions options_;
    std::vector<Rect> rects_;
    std::vector<Spread> spreads_;
    std::vector<int> spreadOf_;
    double width_ = 0, height_ = 0, maxPageW_ = 0;
};

}  // namespace lpr::canvas
