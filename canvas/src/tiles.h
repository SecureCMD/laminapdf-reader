// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Tiles: a page drawn at a level is cut into square tiles of a fixed pixel size. Level n draws at
// 2^(n/2) device pixels per point, so consecutive levels differ by a factor of about 1.41.
#pragma once

#include <laminapdf/laminapdf.h>

#include <cstddef>
#include <cstdint>
#include <functional>

#include "geometry.h"

namespace lpr::canvas {

constexpr int kMinLevel = -24, kMaxLevel = 12;

struct TileKey {
    int32_t page = 0, level = 0, tx = 0, ty = 0;
    bool operator==(const TileKey&) const = default;
};

struct TileKeyHash {
    size_t operator()(const TileKey& k) const {
        uint64_t h = uint64_t(uint32_t(k.page)) * 0x9E3779B97F4A7C15ull;
        h ^= (uint64_t(uint32_t(k.level)) << 40) ^ (uint64_t(uint32_t(k.tx)) << 20) ^ uint64_t(uint32_t(k.ty));
        h *= 0xBF58476D1CE4E5B9ull;
        return size_t(h ^ (h >> 31));
    }
};

double levelScale(int level);
// The level that draws at least 'zoom' pixels per point.
int levelFor(double zoom);

// A page at one level: its pixel size and tile counts.
struct PageGrid {
    int width = 0, height = 0;  // pixels
    int columns = 0, rows = 0;
    double scaleX = 1, scaleY = 1;  // pixels per point, after rounding to whole pixels
};

PageGrid pageGrid(const lp_page_box& box, double pageWidthPt, double pageHeightPt, int level, int tileSize);
// The matrix that renders tile (tx, ty) of the page at that level into a bitmap of the tile's size,
// shifted one pixel in so that the bitmap carries a one-pixel bleed around the tile.
void tileMatrix(const lp_page_box& box, const PageGrid& grid, int tx, int ty, int tileSize, double out[6]);
// The tile's rectangle in document points, given the page's rectangle in the layout.
Rect tileRect(const Rect& page, const PageGrid& grid, int tx, int ty, int tileSize);
// Pixel size of a tile on the page (the last column and row are smaller).
void tileSize(const PageGrid& grid, int tx, int ty, int tileSize, int* w, int* h);
// Pixel size of the tile's bitmap to render: its size plus one pixel of bleed on every side.
void tileBitmapSize(const PageGrid& grid, int tx, int ty, int tileSize, int* w, int* h);

}  // namespace lpr::canvas
