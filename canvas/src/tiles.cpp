// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "tiles.h"

#include <algorithm>
#include <cmath>

namespace lpr::canvas {

double levelScale(int level) {
    return std::exp2(level / 2.0);
}

int levelFor(double zoom) {
    if (!(zoom > 0)) return 0;
    const int l = int(std::ceil(2 * std::log2(zoom) - 1e-9));
    return std::clamp(l, kMinLevel, kMaxLevel);
}

PageGrid pageGrid(const lp_page_box& box, double w, double h, int level, int tileSize) {
    PageGrid g;
    const double s = levelScale(level);
    g.width = std::max(1, int(std::lround(w * s)));
    g.height = std::max(1, lp_fit_height(&box, g.width));
    g.columns = (g.width + tileSize - 1) / tileSize;
    g.rows = (g.height + tileSize - 1) / tileSize;
    g.scaleX = w > 0 ? g.width / w : s;
    g.scaleY = h > 0 ? g.height / h : s;
    return g;
}

void tileMatrix(const lp_page_box& box, const PageGrid& g, int tx, int ty, int tileSize, double out[6]) {
    lp_fit_matrix(&box, g.width, 1.0, out);
    out[4] -= double(tx) * tileSize - 1.0;  // the bitmap has a one-pixel bleed around the tile
    out[5] -= double(ty) * tileSize - 1.0;
}

Rect tileRect(const Rect& page, const PageGrid& g, int tx, int ty, int tileSize) {
    int w, h;
    canvas::tileSize(g, tx, ty, tileSize, &w, &h);
    return {page.x + tx * tileSize / g.scaleX, page.y + ty * tileSize / g.scaleY, w / g.scaleX, h / g.scaleY};
}

void tileSize(const PageGrid& g, int tx, int ty, int tileSize, int* w, int* h) {
    *w = std::min(tileSize, g.width - tx * tileSize);
    *h = std::min(tileSize, g.height - ty * tileSize);
}

void tileBitmapSize(const PageGrid& g, int tx, int ty, int edge, int* w, int* h) {
    tileSize(g, tx, ty, edge, w, h);
    *w += 2;
    *h += 2;
}

}  // namespace lpr::canvas
