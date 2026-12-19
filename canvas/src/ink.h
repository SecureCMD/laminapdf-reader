// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Ink strokes: their points, the triangles that draw one on screen while the page has not been drawn with it
// yet, and how near a point lies.
#pragma once

#include <cstddef>
#include <vector>

namespace lpr::canvas {

// A point of a stroke: where, and the stroke's whole width there, in the same units.
struct InkPoint {
    double x, y, w;
};

// Triangles (x, y per vertex) covering a stroke: a band between each pair of points, narrowing or widening with
// them, and a disc at every point for round joins and caps. Appends to out.
void strokeTriangles(const std::vector<InkPoint>& points, std::vector<float>* out);

// How far a point lies outside a stroke's outline (0 inside it).
double strokeDistance(const std::vector<InkPoint>& points, double x, double y);

// Drops points closer than minStep to the last one kept (the last point is always kept).
void thinStroke(std::vector<InkPoint>* points, double minStep);

}  // namespace lpr::canvas
