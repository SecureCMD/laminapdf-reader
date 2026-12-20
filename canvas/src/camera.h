// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The viewport over the layout and the gestures that move it: pan, pinch zoom around the fingers, and
// fling with exponential decay. Screen units are device pixels; zoom is device pixels per point.
//
// Two ways to read. Continuous: the pages scroll as one strip. Paged: one page fills the screen; taps on
// the left and right thirds and swipes turn pages, and a zoomed page is read in steps of one screen.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "geometry.h"
#include "layout.h"

namespace lpr::canvas {

struct Pointer {
    int32_t id;
    double x, y;
};

class Camera {
public:
    // Tunables (per-device profiles will set them).
    double flingTau = 0.35;        // seconds for the speed to fall to 1/e
    double flingMinSpeed = 60.0;   // px/s: slower releases do not fling
    double flingStopSpeed = 12.0;  // px/s: a fling ends below this
    double maxZoom = 24.0;         // px per point
    double minZoomFactor = 0.5;    // of the fit-width zoom
    double tapSlop = 8.0;          // px a finger may move and still tap
    double tapMaxTime = 0.25;      // s from down to up for a tap
    double doubleTapTime = 0.30;   // s between the two taps
    double doubleTapSlop = 40.0;   // px between the two taps
    double doubleTapZoom = 2.5;    // of the fit-width zoom
    double zoomDuration = 0.22;    // s of the double-tap zoom animation; 0 = instant
    bool flingEnabled = true;      // off on e-paper: every update shows final content
    bool tapTurns = true;          // paged: taps on the side zones turn pages (off: keys only)
    bool tapMenu = false;          // continuous: a tap in the centre asks for the menu (no double tap then)
    double pagedTapMaxTime = 0.5;  // s from down to up for a tap that turns a page
    double tapZone = 0.30;         // width of the previous / next zones, of the screen
    double swipeMin = 0.12;        // of the screen width: a shorter drag at fit is not a swipe
    double stepOverlap = 0.05;     // of the screen kept in view when reading a zoomed page step by step

    enum class Action { None, Menu, Link };
    // Asked on a single tap (screen pixels) before page turns, menus and double taps: true when the tap hit
    // a link, which the caller then follows.
    std::function<bool(double sx, double sy)> tapLink;

    void setLayout(const Layout* layout) { layout_ = layout; }
    void resize(int w, int h);
    // "Width" is across the flow: the layout's width when pages go down, its height when they go across.
    void fitWidth();  // zoom to the layout's width, at the start of the document
    // Zoom to the layout's width keeping the document point at this height of the screen (0 top, 1 bottom).
    void fitWidthKeeping(double screenFraction);

    // Reading mode. Switching keeps the page at the top of the screen.
    void setPaged(bool paged);
    // After the layout changed (spreads, flow, direction): the reading point before the change (a page, and y
    // in 0..1 of it at the top of the screen; see readingPoint), at the fit of the new layout.
    void relayout(int page, double y);
    bool paged() const { return paged_; }
    // The page read: in paged mode the page on screen, otherwise the first page at the top of the screen.
    int page() const;
    // Next (+1) or previous (-1) screen in reading order: a step across a zoomed page, else the next page.
    void turn(int delta);
    void goToPage(int page);
    // A point y (0..1 of the page height) at the top of the screen; paged, the whole page.
    void goToPoint(int page, double y);
    // The inverse of goToPoint: the page read, and in *y the point of it at the top of the screen (0 when paged or
    // reading across).
    int readingPoint(double* y) const;
    void fitPage();  // paged mode: the whole page on screen
    double fitPageZoom() const;

    // Input. Every call gives the pointers that are down after the event; time in seconds. Returns what the
    // shell should do (the centre of a paged screen opens the reading menu).
    Action touch(const std::vector<Pointer>& pointers, double t, bool cancelled);
    bool touching() const { return lastCount_ > 0; }
    // Advances animations to time t (seconds). Returns true while one is running.
    bool advance(double t);
    bool animating() const { return flinging_ || zooming_; }
    // Double tap: zoom in around the point, or back to the page width when already zoomed in.
    void doubleTap(double sx, double sy, double t);

    double zoom() const { return zoom_; }
    double x() const { return x_; }  // document point at the left edge of the screen
    double y() const { return y_; }  // document point at the top edge of the screen
    int viewWidth() const { return vw_; }
    int viewHeight() const { return vh_; }
    Rect visible() const { return {x_, y_, vw_ / zoom_, vh_ / zoom_}; }
    double fitWidthZoom() const;
    double minZoom() const;
    // Velocity of the scroll in document points per second (for prefetch); 0 at rest.
    double velocityY() const { return flinging_ ? -vy_ / zoom_ : 0; }
    double velocityX() const { return flinging_ ? -vx_ / zoom_ : 0; }

    // For tests and commands.
    void set(double x, double y, double zoom);
    void zoomAround(double factor, double sx, double sy);
    void panBy(double dxPx, double dyPx);
    void stop() { flinging_ = zooming_ = false; }  // ends a fling or a zoom animation

private:
    struct Sample {
        double t, x, y;
    };
    void clamp();
    Rect bounds() const;
    const Rect& unit()
        const;  // paged: the spread read  // where the view may go: the whole layout, or the page in paged mode
    Action release(double t);
    void resetGestureReference(const std::vector<Pointer>& p);
    static void centroid(const std::vector<Pointer>& p, double* cx, double* cy, double* spread);

    const Layout* layout_ = nullptr;
    bool paged_ = false;
    int page_ = 0;  // paged mode: the first page of the spread read
    int vw_ = 1, vh_ = 1;
    // A place asked for before the view had a size, shown once it has one.
    int pendingPage_ = -1;
    double pendingY_ = 0;
    double x_ = 0, y_ = 0, zoom_ = 1;

    size_t lastCount_ = 0;
    double refCx_ = 0, refCy_ = 0, refSpread_ = 0;
    std::vector<Sample> samples_;

    bool flinging_ = false;
    double vx_ = 0, vy_ = 0, lastT_ = 0;  // fling velocity in px/s (screen motion)

    // Tap detection.
    double downT_ = 0, downX_ = 0, downY_ = 0;
    bool moved_ = false;
    size_t maxCount_ = 0;
    double lastTapT_ = -1, lastTapX_ = 0, lastTapY_ = 0;

    // Animated zoom around a screen point.
    bool zooming_ = false;
    double zoomT0_ = 0, zoomFrom_ = 1, zoomTo_ = 1, zoomSx_ = 0, zoomSy_ = 0, zoomDocX_ = 0, zoomDocY_ = 0;
};

}  // namespace lpr::canvas
