// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "camera.h"

#include <algorithm>
#include <cmath>

namespace lpr::canvas {

void Camera::resize(int w, int h) {
    const bool first = vw_ <= 1;
    // Keep the point at the top centre in place.
    const double cx = x_ + vw_ / zoom_ / 2;
    vw_ = std::max(1, w);
    vh_ = std::max(1, h);
    if (first) {
        fitWidth();
        return;
    }
    x_ = cx - vw_ / zoom_ / 2;
    clamp();
}

double Camera::fitWidthZoom() const {
    if (!layout_ || layout_->width() <= 0) return 1;
    return vw_ / layout_->width();
}

void Camera::fitWidth() {
    zoom_ = fitWidthZoom();
    x_ = 0;
    y_ = 0;
    flinging_ = false;
    clamp();
}

void Camera::set(double x, double y, double zoom) {
    x_ = x;
    y_ = y;
    zoom_ = zoom;
    clamp();
}

void Camera::zoomAround(double factor, double sx, double sy) {
    const double docX = x_ + sx / zoom_, docY = y_ + sy / zoom_;
    const double minZoom = fitWidthZoom() * minZoomFactor;
    zoom_ = std::clamp(zoom_ * factor, minZoom, std::max(minZoom, maxZoom));
    x_ = docX - sx / zoom_;
    y_ = docY - sy / zoom_;
    clamp();
}

void Camera::panBy(double dxPx, double dyPx) {
    x_ -= dxPx / zoom_;
    y_ -= dyPx / zoom_;
    clamp();
}

void Camera::clamp() {
    if (!layout_) return;
    const double viewW = vw_ / zoom_, viewH = vh_ / zoom_;
    if (layout_->width() <= viewW)
        x_ = (layout_->width() - viewW) / 2;
    else
        x_ = std::clamp(x_, 0.0, layout_->width() - viewW);
    if (layout_->height() <= viewH)
        y_ = (layout_->height() - viewH) / 2;
    else
        y_ = std::clamp(y_, 0.0, layout_->height() - viewH);
}

void Camera::centroid(const std::vector<Pointer>& p, double* cx, double* cy, double* spread) {
    double sx = 0, sy = 0;
    for (const Pointer& q : p) sx += q.x, sy += q.y;
    *cx = sx / double(p.size());
    *cy = sy / double(p.size());
    double s = 0;
    for (const Pointer& q : p) s += std::hypot(q.x - *cx, q.y - *cy);
    *spread = s / double(p.size());
}

void Camera::resetGestureReference(const std::vector<Pointer>& p) {
    lastCount_ = p.size();
    samples_.clear();
    if (!p.empty()) centroid(p, &refCx_, &refCy_, &refSpread_);
}

void Camera::touch(const std::vector<Pointer>& p, double t, bool cancelled) {
    if (cancelled) {
        flinging_ = false;
        lastTapT_ = -1;
        resetGestureReference({});
        return;
    }
    if (!p.empty() && lastCount_ == 0) {
        // A new gesture: stop animations and start tap detection.
        zooming_ = false;
        downT_ = t;
        downX_ = p[0].x;
        downY_ = p[0].y;
        moved_ = false;
        maxCount_ = 0;
    }
    maxCount_ = std::max(maxCount_, p.size());
    if (!p.empty() && std::hypot(p[0].x - downX_, p[0].y - downY_) > tapSlop) moved_ = true;
    if (p.empty() && lastCount_ > 0 && maxCount_ == 1 && !moved_ && t - downT_ <= tapMaxTime) {
        if (lastTapT_ >= 0 && t - lastTapT_ <= doubleTapTime &&
            std::hypot(downX_ - lastTapX_, downY_ - lastTapY_) <= doubleTapSlop) {
            lastTapT_ = -1;
            resetGestureReference({});
            doubleTap(downX_, downY_, t);
            return;
        }
        lastTapT_ = t;
        lastTapX_ = downX_;
        lastTapY_ = downY_;
    }
    if (p.empty()) {
        // Release: fling with the velocity of the last ~80 ms of motion.
        if (lastCount_ == 1 && samples_.size() >= 2) {
            const Sample& last = samples_.back();
            const Sample* from = &samples_.front();
            for (const Sample& s : samples_)
                if (last.t - s.t <= 0.08) {
                    from = &s;
                    break;
                }
            const double dt = last.t - from->t;
            if (dt > 0.005 && t - last.t < 0.05) {
                vx_ = (last.x - from->x) / dt;
                vy_ = (last.y - from->y) / dt;
                if (std::hypot(vx_, vy_) >= flingMinSpeed) {
                    flinging_ = true;
                    lastT_ = t;
                }
            }
        }
        resetGestureReference({});
        return;
    }
    if (p.size() != lastCount_) {
        // A finger went down or up: continue from here without a jump.
        if (lastCount_ == 0) flinging_ = false;
        resetGestureReference(p);
        samples_.push_back({t, refCx_, refCy_});
        return;
    }
    double cx, cy, spread;
    centroid(p, &cx, &cy, &spread);
    if (p.size() >= 2 && refSpread_ > 1 && spread > 1) {
        // Zoom around the previous centroid, then move with the centroid.
        zoomAround(spread / refSpread_, refCx_, refCy_);
    }
    panBy(cx - refCx_, cy - refCy_);
    refCx_ = cx;
    refCy_ = cy;
    refSpread_ = spread;
    samples_.push_back({t, cx, cy});
    if (samples_.size() > 32) samples_.erase(samples_.begin(), samples_.begin() + 16);
}

void Camera::doubleTap(double sx, double sy, double t) {
    const double fit = fitWidthZoom();
    flinging_ = false;
    zoomFrom_ = zoom_;
    zoomTo_ = zoom_ < fit * (1 + doubleTapZoom) / 2 ? std::min(maxZoom, fit * doubleTapZoom) : fit;
    zoomSx_ = sx;
    zoomSy_ = sy;
    zoomDocX_ = x_ + sx / zoom_;
    zoomDocY_ = y_ + sy / zoom_;
    zoomT0_ = t;
    zooming_ = true;
}

bool Camera::advance(double t) {
    if (zooming_) {
        const double u = zoomDuration > 0 ? std::clamp((t - zoomT0_) / zoomDuration, 0.0, 1.0) : 1.0;
        const double e = 1 - (1 - u) * (1 - u) * (1 - u);  // ease out
        // Interpolate in log space so that the speed of zooming looks even.
        zoom_ = std::exp(std::log(zoomFrom_) + (std::log(zoomTo_) - std::log(zoomFrom_)) * e);
        x_ = zoomDocX_ - zoomSx_ / zoom_;
        y_ = zoomDocY_ - zoomSy_ / zoom_;
        clamp();
        if (u >= 1) zooming_ = false;
        return zooming_;
    }
    if (!flinging_) return false;
    const double dt = std::clamp(t - lastT_, 0.0, 0.1);
    lastT_ = t;
    // Exact integral of v0 * exp(-t / tau) over dt.
    const double k = std::exp(-dt / flingTau);
    const double dx = vx_ * flingTau * (1 - k), dy = vy_ * flingTau * (1 - k);
    vx_ *= k;
    vy_ *= k;
    const double beforeX = x_, beforeY = y_;
    panBy(dx, dy);
    // Stop a component that hit an edge.
    if (std::abs(dx) > 1e-9 && x_ == beforeX) vx_ = 0;
    if (std::abs(dy) > 1e-9 && y_ == beforeY) vy_ = 0;
    if (std::hypot(vx_, vy_) < flingStopSpeed) flinging_ = false;
    return flinging_;
}

}  // namespace lpr::canvas
