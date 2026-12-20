// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "ink.h"

#include <algorithm>
#include <cmath>

namespace lpr::canvas {
namespace {

constexpr double kPi = 3.14159265358979323846;

void vertex(std::vector<float>* out, double x, double y) {
    out->push_back(float(x));
    out->push_back(float(y));
}

void disc(std::vector<float>* out, double cx, double cy, double r) {
    if (!(r > 0)) return;
    // About one segment per 2 px of circumference: round to the eye at any size.
    const int n = std::clamp(int(std::ceil(2 * kPi * r / 2)), 8, 64);
    double px = cx + r, py = cy;
    for (int i = 1; i <= n; ++i) {
        const double a = 2 * kPi * i / n;
        const double qx = cx + r * std::cos(a), qy = cy + r * std::sin(a);
        vertex(out, cx, cy);
        vertex(out, px, py);
        vertex(out, qx, qy);
        px = qx, py = qy;
    }
}

}  // namespace

void strokeTriangles(const std::vector<InkPoint>& p, std::vector<float>* out) {
    for (size_t i = 0; i < p.size(); ++i) {
        disc(out, p[i].x, p[i].y, p[i].w / 2);
        if (i == 0) continue;
        const InkPoint& a = p[i - 1];
        const InkPoint& b = p[i];
        const double dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
        if (len < 1e-9) continue;
        const double nx = -dy / len, ny = dx / len;  // unit normal
        const double ra = a.w / 2, rb = b.w / 2;
        const double ax0 = a.x + nx * ra, ay0 = a.y + ny * ra, ax1 = a.x - nx * ra, ay1 = a.y - ny * ra;
        const double bx0 = b.x + nx * rb, by0 = b.y + ny * rb, bx1 = b.x - nx * rb, by1 = b.y - ny * rb;
        vertex(out, ax0, ay0);
        vertex(out, bx0, by0);
        vertex(out, bx1, by1);
        vertex(out, ax0, ay0);
        vertex(out, bx1, by1);
        vertex(out, ax1, ay1);
    }
}

double strokeDistance(const std::vector<InkPoint>& p, double x, double y) {
    double best = INFINITY;
    for (size_t i = 0; i < p.size(); ++i) {
        best = std::min(best, std::hypot(x - p[i].x, y - p[i].y) - p[i].w / 2);
        if (i == 0) continue;
        const InkPoint& a = p[i - 1];
        const InkPoint& b = p[i];
        const double dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
        if (len2 < 1e-18) continue;
        const double t = std::clamp(((x - a.x) * dx + (y - a.y) * dy) / len2, 0.0, 1.0);
        const double w = a.w + (b.w - a.w) * t;
        best = std::min(best, std::hypot(x - (a.x + t * dx), y - (a.y + t * dy)) - w / 2);
    }
    return std::max(0.0, best);
}

void thinStroke(std::vector<InkPoint>* points, double minStep) {
    std::vector<InkPoint>& p = *points;
    if (p.size() < 3) return;
    std::vector<InkPoint> kept{p.front()};
    for (size_t i = 1; i + 1 < p.size(); ++i)
        if (std::hypot(p[i].x - kept.back().x, p[i].y - kept.back().y) >= minStep) kept.push_back(p[i]);
    kept.push_back(p.back());
    p = std::move(kept);
}

}  // namespace lpr::canvas
