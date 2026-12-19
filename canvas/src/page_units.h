// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <laminapdf/laminapdf.h>

#include <algorithm>
#include <cmath>

#include "geometry.h"

namespace lpr::canvas {

// A point in page units as a fraction of the displayed page (rotated as shown), from its top left: u across,
// v down, 0..1 inside the page.
inline void pageFraction(const lp_page_box& b, double x, double y, double* u, double* v) {
    const double x0 = std::min(b.x0, b.x1), x1 = std::max(b.x0, b.x1);
    const double y0 = std::min(b.y0, b.y1), y1 = std::max(b.y0, b.y1);
    const double w = std::max(1e-9, x1 - x0), h = std::max(1e-9, y1 - y0);
    switch (b.rotate) {
        case 90: *u = (y - y0) / h, *v = (x - x0) / w; break;
        case 180: *u = (x1 - x) / w, *v = (y - y0) / h; break;
        case 270: *u = (y1 - y) / h, *v = (x1 - x) / w; break;
        default: *u = (x - x0) / w, *v = (y1 - y) / h; break;
    }
}

// The inverse of pageFraction: a fraction of the displayed page back to page units.
inline void pagePoint(const lp_page_box& b, double u, double v, double* x, double* y) {
    const double x0 = std::min(b.x0, b.x1), x1 = std::max(b.x0, b.x1);
    const double y0 = std::min(b.y0, b.y1), y1 = std::max(b.y0, b.y1);
    const double w = x1 - x0, h = y1 - y0;
    switch (b.rotate) {
        case 90: *y = y0 + u * h, *x = x0 + v * w; break;
        case 180: *x = x1 - u * w, *y = y0 + v * h; break;
        case 270: *y = y1 - u * h, *x = x1 - v * w; break;
        default: *x = x0 + u * w, *y = y1 - v * h; break;
    }
}

// The bounding box of a quad as fractions of the displayed page.
inline Rect quadFraction(const lp_page_box& b, const lp_quad& q) {
    const double xs[4] = {q.x0, q.x1, q.x2, q.x3}, ys[4] = {q.y0, q.y1, q.y2, q.y3};
    double u0 = INFINITY, v0 = INFINITY, u1 = -INFINITY, v1 = -INFINITY;
    for (int i = 0; i < 4; ++i) {
        double u, v;
        pageFraction(b, xs[i], ys[i], &u, &v);
        u0 = std::min(u0, u), u1 = std::max(u1, u), v0 = std::min(v0, v), v1 = std::max(v1, v);
    }
    return {u0, v0, u1 - u0, v1 - v0};
}

// Where a destination's view starts below the top of the page, 0..1 of its displayed height.
inline float targetY(const lp_page_box& b, const lp_action& a) {
    const double w = std::abs(b.x1 - b.x0), h = std::abs(b.y1 - b.y0);
    double from = NAN, size = h;
    switch (b.rotate) {
        case 90: from = a.left - std::min(b.x0, b.x1), size = w; break;
        case 180: from = a.top - std::min(b.y0, b.y1); break;
        case 270: from = std::max(b.x0, b.x1) - a.left, size = w; break;
        default: from = std::max(b.y0, b.y1) - a.top; break;
    }
    if (!std::isfinite(from) || !(size > 0)) return 0;
    return float(std::clamp(from / size, 0.0, 1.0));
}

// A rectangle of the page in fractions, placed on the page's rectangle in the layout.
inline Rect onPage(const Rect& page, const Rect& f) {
    return {page.x + f.x * page.w, page.y + f.y * page.h, f.w * page.w, f.h * page.h};
}

}  // namespace lpr::canvas
