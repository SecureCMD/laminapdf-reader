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
    const bool atFit = paged_ && zoom_ <= fitPageZoom() * 1.001;
    const bool atFitWidth = !paged_ && std::abs(zoom_ / fitWidthZoom() - 1) < 0.001;
    // Keep the point at the top centre in place.
    const double cx = x_ + vw_ / zoom_ / 2;
    vw_ = std::max(1, w);
    vh_ = std::max(1, h);
    if (first) {
        if (paged_)
            fitPage();
        else
            fitWidth();
        if (pendingPage_ > 0 || pendingY_ > 0) goToPoint(pendingPage_, pendingY_);
        pendingPage_ = -1;
        return;
    }
    if (atFit) {
        fitPage();
        return;
    }
    if (atFitWidth) {  // a width change (rotation, a sidebar) keeps the page fitted and the top line in place
        fitWidthKeeping(0);
        return;
    }
    x_ = cx - vw_ / zoom_ / 2;
    clamp();
}

const Rect& Camera::unit() const {
    return layout_->spread(layout_->spreadOf(std::clamp(page_, 0, layout_->count() - 1)));
}

double Camera::fitPageZoom() const {
    if (!layout_ || layout_->count() == 0) return fitWidthZoom();
    const Rect& r = unit();
    return std::min(vw_ / r.w, vh_ / r.h);
}

double Camera::minZoom() const {
    return paged_ ? fitPageZoom() : fitWidthZoom() * minZoomFactor;
}

void Camera::fitPage() {
    flinging_ = zooming_ = false;
    zoom_ = fitPageZoom();
    clamp();  // centres the page
}

int Camera::page() const {
    if (!layout_ || layout_->count() == 0) return 0;
    if (paged_) return std::clamp(page_, 0, layout_->count() - 1);
    int first = 0, last = -1;
    layout_->pagesIn(visible(), &first, &last);
    return std::clamp(first, 0, layout_->count() - 1);
}

void Camera::setPaged(bool paged) {
    if (paged == paged_) return;
    const int p = page();
    flinging_ = zooming_ = false;
    paged_ = paged;
    if (paged_) {
        goToPage(p);
    } else {
        zoom_ = fitWidthZoom();
        goToPage(p);
    }
}

void Camera::relayout(int page, double y) {
    flinging_ = zooming_ = false;
    if (!paged_) zoom_ = fitWidthZoom();
    goToPoint(page, y);
}

void Camera::goToPage(int page) {
    if (!layout_ || layout_->count() == 0) return;
    page = std::clamp(page, 0, layout_->count() - 1);
    pendingPage_ = vw_ <= 1 ? page : -1;
    pendingY_ = 0;
    flinging_ = zooming_ = false;
    if (paged_) {
        page_ = layout_->spreadFirst(layout_->spreadOf(page));
        fitPage();
        return;
    }
    const Rect& r = layout_->spread(layout_->spreadOf(page));
    if (!layout_->horizontal())
        y_ = r.y - Layout::kGap;
    else if (!layout_->rightToLeft())
        x_ = r.x - Layout::kGap;
    else
        x_ = r.right() + Layout::kGap - vw_ / zoom_;
    clamp();
}

void Camera::goToPoint(int page, double y) {
    if (!layout_ || layout_->count() == 0) return;
    if (paged_ || !(y > 0)) return goToPage(page);
    page = std::clamp(page, 0, layout_->count() - 1);
    goToPage(page);
    if (pendingPage_ >= 0) pendingY_ = std::min(y, 1.0);
    const Rect& r = layout_->page(page);
    y_ = r.y + std::min(y, 1.0) * r.h - Layout::kGap;
    clamp();
}

int Camera::readingPoint(double* y) const {
    *y = 0;
    const int p = page();
    if (!layout_ || layout_->count() == 0 || paged_ || layout_->horizontal()) return p;
    const Rect& r = layout_->page(p);
    if (r.h > 0) *y = std::clamp((y_ + Layout::kGap - r.y) / r.h, 0.0, 1.0);
    return p;
}

void Camera::turn(int delta) {
    if (!layout_ || layout_->count() == 0 || delta == 0) return;
    flinging_ = zooming_ = false;
    if (!paged_) {
        // One screen along the flow, keeping a little of the previous one in view.
        if (!layout_->horizontal())
            panBy(0, -double(delta) * vh_ * (1 - stepOverlap));
        else
            panBy((layout_->rightToLeft() ? 1 : -1) * double(delta) * vw_ * (1 - stepOverlap), 0);
        return;
    }
    const Rect& r = unit();
    const bool rtl = layout_->rightToLeft();
    const int s = layout_->spreadOf(page_);
    const double viewW = vw_ / zoom_, viewH = vh_ / zoom_, eps = 0.5 / zoom_;
    const double stepX = viewW * (1 - stepOverlap), stepY = viewH * (1 - stepOverlap);
    // Reading order across a zoomed spread: along the row (left to right, or right to left), then the next
    // row from its start.
    const double rowStart = rtl ? r.right() - viewW : r.x, rowEnd = rtl ? r.x : r.right() - viewW;
    const double dir = rtl ? -1 : 1;
    const bool atRowEnd = rtl ? x_ <= rowEnd + eps : x_ >= rowEnd - eps;
    const bool atRowStart = rtl ? x_ >= rowStart - eps : x_ <= rowStart + eps;
    if (delta > 0) {
        if (!atRowEnd) {
            x_ += dir * stepX;
        } else if (y_ + viewH < r.bottom() - eps) {
            x_ = rowStart;
            y_ += stepY;
        } else if (s + 1 < layout_->spreadCount()) {
            const bool atFit = zoom_ <= fitPageZoom() * 1.001;
            page_ = layout_->spreadFirst(s + 1);
            if (atFit) {
                fitPage();
                return;
            }
            const Rect& n = unit();
            x_ = rtl ? n.right() - viewW : n.x;
            y_ = n.y;
        }
    } else {
        if (!atRowStart) {
            x_ -= dir * stepX;
        } else if (y_ > r.y + eps) {
            x_ = rowEnd;
            y_ -= stepY;
        } else if (s > 0) {
            const bool atFit = zoom_ <= fitPageZoom() * 1.001;
            page_ = layout_->spreadFirst(s - 1);
            if (atFit) {
                fitPage();
                return;
            }
            const Rect& n = unit();
            x_ = rtl ? n.x : n.right() - viewW;
            y_ = n.bottom() - viewH;
        }
    }
    clamp();
}

double Camera::fitWidthZoom() const {
    if (!layout_ || layout_->width() <= 0) return 1;
    return layout_->horizontal() ? vh_ / layout_->height() : vw_ / layout_->width();
}

void Camera::fitWidth() {
    zoom_ = fitWidthZoom();
    // The start of the document: the top, or across from the left (from the right reading right to left).
    x_ = layout_ && layout_->horizontal() && layout_->rightToLeft() ? layout_->width() : 0;
    y_ = 0;
    flinging_ = false;
    clamp();
}

void Camera::fitWidthKeeping(double f) {
    flinging_ = zooming_ = false;
    if (layout_ && layout_->horizontal()) {
        const double docX = x_ + f * vw_ / zoom_;
        zoom_ = fitWidthZoom();
        x_ = docX - f * vw_ / zoom_;
        y_ = 0;
    } else {
        const double docY = y_ + f * vh_ / zoom_;
        zoom_ = fitWidthZoom();
        x_ = 0;
        y_ = docY - f * vh_ / zoom_;
    }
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
    const double lo = minZoom();
    zoom_ = std::clamp(zoom_ * factor, lo, std::max(lo, maxZoom));
    x_ = docX - sx / zoom_;
    y_ = docY - sy / zoom_;
    clamp();
}

void Camera::panBy(double dxPx, double dyPx) {
    x_ -= dxPx / zoom_;
    y_ -= dyPx / zoom_;
    clamp();
}

Rect Camera::bounds() const {
    if (paged_ && layout_->count() > 0) return unit();
    return {0, 0, layout_->width(), layout_->height()};
}

void Camera::clamp() {
    if (!layout_) return;
    const Rect b = bounds();
    const double viewW = vw_ / zoom_, viewH = vh_ / zoom_;
    if (b.w <= viewW)
        x_ = b.x + (b.w - viewW) / 2;
    else
        x_ = std::clamp(x_, b.x, b.right() - viewW);
    if (b.h <= viewH)
        y_ = b.y + (b.h - viewH) / 2;
    else
        y_ = std::clamp(y_, b.y, b.bottom() - viewH);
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

Camera::Action Camera::touch(const std::vector<Pointer>& p, double t, bool cancelled) {
    if (cancelled) {
        flinging_ = false;
        lastTapT_ = -1;
        resetGestureReference({});
        return Action::None;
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
    if (p.empty()) {
        const Action a = lastCount_ > 0 ? release(t) : Action::None;
        resetGestureReference({});
        return a;
    }
    if (p.size() != lastCount_) {
        // A finger went down or up: continue from here without a jump.
        if (lastCount_ == 0) flinging_ = false;
        resetGestureReference(p);
        samples_.push_back({t, refCx_, refCy_});
        return Action::None;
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
    return Action::None;
}

Camera::Action Camera::release(double t) {
    const bool single = maxCount_ == 1;
    if (single && !moved_ && t - downT_ <= std::max(tapMaxTime, pagedTapMaxTime) && tapLink &&
        tapLink(downX_, downY_)) {
        lastTapT_ = -1;  // not the first half of a double tap
        return Action::Link;
    }
    if (paged_ && single) {
        // Taps act at once (no double tap here, so no wait): left and right zones turn, the centre opens the
        // menu. A swipe at fit turns too; on a zoomed page a drag only pans.
        if (!moved_ && t - downT_ <= pagedTapMaxTime) {
            // Reading right to left, the left zone goes forward.
            const int leftZone = layout_ && layout_->rightToLeft() ? +1 : -1;
            if (tapTurns && downX_ < vw_ * tapZone) {
                turn(leftZone);
            } else if (tapTurns && downX_ > vw_ * (1 - tapZone)) {
                turn(-leftZone);
            } else {
                return Action::Menu;
            }
            return Action::None;
        }
        const bool atFit = zoom_ <= fitPageZoom() * 1.001;
        if (moved_ && atFit && !samples_.empty()) {
            const double dx = samples_.back().x - downX_, dy = samples_.back().y - downY_;
            const bool across = std::abs(dx) >= std::abs(dy);
            // Forward: a swipe to the left (to the right reading right to left), or up.
            const double d = across ? (layout_ && layout_->rightToLeft() ? -dx : dx) : dy;
            if (std::abs(d) >= swipeMin * vw_) turn(d < 0 ? +1 : -1);
            return Action::None;
        }
    }
    if (!paged_ && tapMenu && single && !moved_ && t - downT_ <= pagedTapMaxTime) {
        if (downX_ >= vw_ * tapZone && downX_ <= vw_ * (1 - tapZone)) return Action::Menu;
        return Action::None;
    }
    if (!paged_ && single && !moved_ && t - downT_ <= tapMaxTime) {
        if (lastTapT_ >= 0 && t - lastTapT_ <= doubleTapTime &&
            std::hypot(downX_ - lastTapX_, downY_ - lastTapY_) <= doubleTapSlop) {
            lastTapT_ = -1;
            doubleTap(downX_, downY_, t);
            return Action::None;
        }
        lastTapT_ = t;
        lastTapX_ = downX_;
        lastTapY_ = downY_;
    }
    // Fling with the velocity of the last ~80 ms of motion.
    if (flingEnabled && lastCount_ == 1 && samples_.size() >= 2) {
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
    return Action::None;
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
    if (zoomDuration <= 0) advance(t);  // instant: no in-between frames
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
