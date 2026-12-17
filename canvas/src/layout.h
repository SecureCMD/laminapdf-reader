// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Continuous vertical layout: pages stacked top to bottom, centred on the widest page. Document units are
// PDF points (1/72 in) of the pages as displayed (after their /Rotate).
#pragma once

#include <vector>

#include "geometry.h"

namespace lpr::canvas {

class Layout {
public:
    static constexpr double kGap = 12.0;  // points between pages and around the document

    void set(std::vector<double> widths, std::vector<double> heights);
    int count() const { return int(rects_.size()); }
    const Rect& page(int i) const { return rects_[size_t(i)]; }
    double width() const { return width_; }    // including the outer gaps
    double height() const { return height_; }  // including the outer gaps
    // First and last page that intersect the band [y0, y1); first > last when none.
    void pagesIn(double y0, double y1, int* first, int* last) const;

private:
    std::vector<Rect> rects_;
    double width_ = 0, height_ = 0;
};

}  // namespace lpr::canvas
