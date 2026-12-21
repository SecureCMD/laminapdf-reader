// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Layout of the pages. Continuous: pages stacked top to bottom, centred on the widest page. Spread: slot 0
// is page 0 alone and slot n > 0 holds pages (2n-1, 2n) side by side, centred, one slot above the next.
// Document units are PDF points (1/72 in) of the pages as displayed (after their /Rotate).
#pragma once

#include <vector>

#include "geometry.h"

namespace lpr::canvas {

class Layout {
public:
    static constexpr double kGap = 12.0;  // points between pages and around the document

    void set(std::vector<double> widths, std::vector<double> heights);
    // Spread: slot 0 is page 0 alone; slot n > 0 holds pages (2n-1, 2n) side by side, centred horizontally
    // with kGap between them. Off: one page per slot, stacked vertically.
    void setSpread(bool on);
    bool spread() const { return spread_; }
    int count() const { return int(rects_.size()); }
    const Rect& page(int i) const { return rects_[size_t(i)]; }
    double width() const { return width_; }    // including the outer gaps
    double height() const { return height_; }  // including the outer gaps
    // First and last page that intersect the band [y0, y1); first > last when none.
    void pagesIn(double y0, double y1, int* first, int* last) const;
    // Slots: the pages shown together. slotOf is the slot holding a page, slotRange its pages (first >
    // last when the slot is past the end), slotRect the bounding rectangle of the page's slot.
    int slotCount() const;
    int slotOf(int page) const;
    void slotRange(int slot, int* first, int* last) const;
    Rect slotRect(int page) const;

private:
    void recompute();
    std::vector<double> widths_, heights_;
    std::vector<Rect> rects_;
    double width_ = 0, height_ = 0;
    bool spread_ = false;
};

}  // namespace lpr::canvas
