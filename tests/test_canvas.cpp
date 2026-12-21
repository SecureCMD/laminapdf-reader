// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <laminapdf_reader/canvas.h>

#include <laminapdf/laminapdf.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "backend.h"
#include "camera.h"
#include "canvas_internal.h"
#include "check.h"
#include "layout.h"
#include "pdf_fixture.h"
#include "tiles.h"

using namespace lpr::canvas;

namespace {

bool near(double a, double b, double eps = 1e-6) {
    return std::abs(a - b) <= eps;
}

Layout threePages() {
    Layout l;
    l.set({612, 400, 612}, {792, 300, 792});
    return l;
}

// Records what the compositor draws.
struct Recorder : Backend {
    struct Texture {
        int w, h;
        uint32_t centre;              // pixel at the centre, as stored
        std::vector<uint32_t> pixels; // every pixel as uploaded, bleed included
    };
    struct Draw {
        uint32_t texture;
        int x, y, w, h;
    };
    std::map<uint32_t, Texture> textures;
    std::vector<Draw> frameDraws, lastDraws;
    uint32_t next = 1;
    int frames = 0, fills = 0, draws = 0, destroyed = 0;
    float gamma = 1, saturation = 1;
    int invert = 0;
    uint32_t createTexture(int w, int h, const void* px) override {
        const auto* p = static_cast<const uint32_t*>(px);
        Texture t{w, h, p[size_t(h / 2) * size_t(w) + size_t(w / 2)], {}};
        t.pixels.assign(p, p + size_t(w) * size_t(h));
        textures[next] = std::move(t);
        return next++;
    }
    void destroyTexture(uint32_t t) override {
        textures.erase(t);
        ++destroyed;
    }
    void contextLost() override { textures.clear(); }
    uint32_t clear = 0;
    void begin(int, int, uint32_t argb) override {
        clear = argb;
        ++frames;
        fills = draws = 0;
        frameDraws.clear();
    }
    void fillRect(int, int, int, int, uint32_t) override { ++fills; }
    void drawTexture(uint32_t t, int x, int y, int w, int h) override {
        CHECK(textures.count(t) == 1);
        ++draws;
        frameDraws.push_back({t, x, y, w, h});
    }
    void setTone(float g, float s) override {
        gamma = g;
        saturation = s;
    }
    void setInvert(int on) override { invert = on; }
    void end() override { lastDraws = frameDraws; }
};

std::string writeTemp(const std::string& name, const std::string& bytes) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream f(path, std::ios::binary);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return path.string();
}

struct Fixture {
    lpr_core* core = nullptr;
    lpr_canvas* canvas = nullptr;
    Recorder* rec = nullptr;
    std::vector<std::pair<int, int>> events;  // kind, value
    explicit Fixture(int64_t cacheBytes = 0) {
        lpr_core_create(&core);
        lpr_canvas_options o;
        lpr_canvas_options_init(&o);
        o.threads = 2;
        o.tile_size = 256;
        o.cache_bytes = cacheBytes;
        o.event = [](void* user, lpr_canvas_event e, int v) {
            static_cast<Fixture*>(user)->events.push_back({int(e), v});
        };
        o.event_user = this;
        lpr_canvas_create(core, &o, &canvas);
        auto r = std::make_unique<Recorder>();
        rec = r.get();
        attachBackend(canvas, std::move(r));
    }
    ~Fixture() {
        lpr_canvas_gpu_detach(canvas, 0);
        lpr_canvas_destroy(canvas);
        lpr_core_destroy(core);
    }
    // Draws until no tile is left to render or upload.
    void settle(int64_t& t) {
        for (int i = 0; i < 200; ++i) {
            waitIdle(canvas);
            t += 16'666'667;
            if (!(lpr_canvas_draw(canvas, t) & LPR_DRAW_AGAIN)) {
                waitIdle(canvas);
                lpr_canvas_stats s;
                lpr_canvas_stats_init(&s);
                lpr_canvas_get_stats(canvas, &s);
                if (s.tiles_queued == 0 && s.tiles_rendering == 0) {
                    t += 16'666'667;
                    if (!(lpr_canvas_draw(canvas, t) & LPR_DRAW_AGAIN)) return;
                }
            }
        }
    }
};

}  // namespace

// A full page rendered by the engine at width pixels (what the single-page render is).
struct EnginePage {
    int w = 0, h = 0;
    std::vector<uint32_t> pixels;
};

bool renderEngineTile(lp_document* doc, int pageIndex, lp_page_box box, double wPt, double hPt, int level, int tx,
                      int ty, int tileEdge, EnginePage* out) {
    const PageGrid g = pageGrid(box, wPt, hPt, level, tileEdge);
    int bw = 0, bh = 0;
    tileBitmapSize(g, tx, ty, tileEdge, &bw, &bh);
    out->w = bw;
    out->h = bh;
    out->pixels.assign(size_t(bw) * size_t(bh), 0xFFFFFFFFu);
    lp_page* page = nullptr;
    lp_load_options lo;
    lp_load_options_init(&lo);
    lo.text = 0;
    if (lp_page_load(doc, pageIndex, &lo, &page) != LP_OK) return false;
    lp_render_params rp;
    lp_render_params_init(&rp);
    tileMatrix(box, g, tx, ty, tileEdge, rp.matrix);
    rp.background = 0xFFFFFFFFu;
    rp.threads = 1;
    lp_bitmap bm{out->pixels.data(), bw, bh, size_t(bw) * 4, LP_PIXEL_NATIVE};
    const lp_status st = lp_page_render(page, &rp, &bm);
    lp_page_close(page);
    return st == LP_OK;
}

TEST_CASE("layout stacks pages centred") {
    Layout l = threePages();
    CHECK_EQ(l.count(), 3);
    CHECK(near(l.width(), 612 + 2 * Layout::kGap));
    CHECK(near(l.page(1).x, Layout::kGap + 106));
    CHECK(near(l.page(1).y, Layout::kGap * 2 + 792));
    CHECK(near(l.height(), 792 + 300 + 792 + 4 * Layout::kGap));
    int a, b;
    l.pagesIn(0, 20, &a, &b);
    CHECK_EQ(a, 0);
    CHECK_EQ(b, 0);
    l.pagesIn(0, 10, &a, &b);  // the top margin only
    CHECK(a > b);
    l.pagesIn(800, 1200, &a, &b);
    CHECK_EQ(a, 0);
    CHECK_EQ(b, 2);
    l.pagesIn(805, 810, &a, &b);  // the gap between pages 0 and 1
    CHECK(a > b);
}

TEST_CASE("spread layout puts the cover alone and the pairs side by side") {
    Layout l;
    l.set(std::vector<double>(5, 612), std::vector<double>(5, 792));
    CHECK_EQ(l.slotCount(), 5);  // continuous: one page per slot
    CHECK_EQ(l.slotOf(2), 2);
    l.setSpread(true);
    CHECK_EQ(l.slotCount(), 3);  // 0 | (1,2) | (3,4)
    CHECK_EQ(l.slotOf(0), 0);
    CHECK_EQ(l.slotOf(1), 1);
    CHECK_EQ(l.slotOf(2), 1);
    CHECK_EQ(l.slotOf(3), 2);
    CHECK_EQ(l.slotOf(4), 2);
    int f = -1, last = -1;
    l.slotRange(0, &f, &last);
    CHECK_EQ(f, 0);
    CHECK_EQ(last, 0);
    l.slotRange(1, &f, &last);
    CHECK_EQ(f, 1);
    CHECK_EQ(last, 2);
    l.slotRange(2, &f, &last);
    CHECK_EQ(f, 3);
    CHECK_EQ(last, 4);
    l.slotRange(3, &f, &last);
    CHECK(f > last);  // past the end
    const double centre = l.width() / 2;
    CHECK(near(l.page(0).x + 306, centre));  // the cover is centred alone
    CHECK(near(l.page(2).x - l.page(1).right(), Layout::kGap));
    CHECK(near(l.page(1).y, l.page(2).y));
    CHECK(near(l.page(1).x + (l.page(2).right() - l.page(1).x) / 2, centre));
    CHECK(near(l.slotRect(1).w, 612 * 2 + Layout::kGap));
    CHECK(near(l.slotRect(2).x, l.page(3).x));
    l.setSpread(false);
    CHECK(near(l.width(), 612 + 2 * Layout::kGap));
    CHECK(near(l.page(1).y, Layout::kGap * 2 + 792));
}

TEST_CASE("paged spread camera fits the pair and turns slot by slot") {
    Layout l;
    l.set(std::vector<double>(5, 612), std::vector<double>(5, 792));
    l.setSpread(true);
    Camera c;
    c.setLayout(&l);
    c.setPaged(true);
    c.setSpread(true);
    c.resize(800, 600);
    c.goToPage(0);
    CHECK_EQ(c.page(), 0);
    CHECK(near(c.zoom(), std::min(800 / 612.0, 600 / 792.0)));  // the cover alone
    double t = 1;
    auto tap = [&](double x, double y) {
        c.touch({{1, x, y}}, t, false);
        t += 0.1;
        Camera::Action a = c.touch({}, t, false);
        t += 1;
        return a;
    };
    CHECK(tap(750, 300) == Camera::Action::None);
    CHECK_EQ(c.page(), 1);  // the pair (1, 2)
    CHECK(near(c.zoom(), 800 / (612 * 2 + Layout::kGap)));
    CHECK(tap(50, 300) == Camera::Action::None);
    CHECK_EQ(c.page(), 0);
    CHECK(tap(750, 300) == Camera::Action::None);
    CHECK(tap(750, 300) == Camera::Action::None);
    CHECK_EQ(c.page(), 3);  // the pair (3, 4)
    CHECK(tap(50, 300) == Camera::Action::None);
    CHECK_EQ(c.page(), 1);
    // Page 2 lives in the same slot as page 1: the pair is framed, not the single page.
    c.goToPage(2);
    CHECK_EQ(c.page(), 2);
    CHECK(near(c.zoom(), 800 / (612 * 2 + Layout::kGap)));
    // Zoomed in, turns step across the pair screen by screen before moving to the next slot.
    c.goToPage(1);
    c.zoomAround(2, 400, 300);
    CHECK(c.zoom() > c.fitPageZoom());
    const double startX = c.x(), startY = c.y();
    int steps = 0;
    while (c.page() == 1 && steps < 12) {
        c.turn(+1);
        ++steps;
    }
    CHECK(steps >= 2);      // the pair is read in more than one screen
    CHECK_EQ(c.page(), 3);  // then the next slot
    CHECK(c.x() != startX || c.y() != startY);
    // Continuous mode ignores spread: its camera is fit width on the vertical layout.
    c.setSpread(false);
    l.setSpread(false);
    c.setPaged(false);
    CHECK(near(c.zoom(), c.fitWidthZoom(), 1e-9));
}

TEST_CASE("tile levels and grids") {
    CHECK_EQ(levelFor(1.0), 0);
    CHECK_EQ(levelFor(1.01), 1);
    CHECK_EQ(levelFor(2.0), 2);
    CHECK_EQ(levelFor(0.5), -2);
    CHECK(levelScale(levelFor(3.3)) >= 3.3);
    lp_page_box box;
    lp_page_box_init(&box);
    box.x1 = 612, box.y1 = 792;
    const PageGrid g = pageGrid(box, 612, 792, 2, 256);  // 1224 x 1584 px
    CHECK_EQ(g.width, 1224);
    CHECK_EQ(g.height, 1584);
    CHECK_EQ(g.columns, 5);
    CHECK_EQ(g.rows, 7);
    const Rect page{10, 20, 612, 792};
    const Rect last = tileRect(page, g, 4, 6, 256);
    CHECK(near(last.right(), page.right()));
    CHECK(near(last.bottom(), page.bottom()));
    int w, h;
    tileSize(g, 4, 6, 256, &w, &h);
    CHECK_EQ(w, 1224 - 4 * 256);
    CHECK_EQ(h, 1584 - 6 * 256);
}

TEST_CASE("camera fits width and clamps") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(1000, 800);
    CHECK(near(c.zoom(), 1000 / l.width()));
    CHECK(near(c.x(), 0));
    c.panBy(0, 500);  // pull down at the top: stays at the top
    CHECK(near(c.y(), 0));
    c.panBy(0, -1e7);  // far past the end: stops at the bottom
    CHECK(near(c.y(), l.height() - 800 / c.zoom()));
}

TEST_CASE("pinch keeps the point under the fingers") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(1000, 800);
    c.set(0, 300, c.zoom());
    const double z0 = c.zoom();
    const double docX = c.x() + 400 / z0, docY = c.y() + 300 / z0;
    c.touch({{1, 350, 300}, {2, 450, 300}}, 0.0, false);
    c.touch({{1, 300, 300}, {2, 500, 300}}, 0.016, false);  // fingers twice as far apart around (400,300)
    CHECK(near(c.zoom(), 2 * z0, 1e-9));
    CHECK(near(c.x() + 400 / c.zoom(), docX, 1e-6));
    CHECK(near(c.y() + 300 / c.zoom(), docY, 1e-6));
    c.touch({}, 0.03, false);
    CHECK(!c.animating());  // no fling after a pinch
}

TEST_CASE("fling decays and stops") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(400, 300);
    c.set(0, 100, 2.0);
    double t = 0;
    double y = 200;
    c.touch({{1, 200, y}}, t, false);
    for (int i = 0; i < 6; ++i) {
        t += 0.008;
        y -= 16;  // 2000 px/s upwards: content scrolls down the document
        c.touch({{1, 200, y}}, t, false);
    }
    t += 0.004;
    c.touch({}, t, false);
    CHECK(c.animating());
    const double start = c.y();
    double prevStep = 1e9;
    bool decaying = true;
    double prev = start;
    for (int i = 0; i < 600 && c.animating(); ++i) {
        t += 1.0 / 120;
        c.advance(t);
        const double step = c.y() - prev;
        if (step > prevStep + 1e-9) decaying = false;
        prevStep = step;
        prev = c.y();
    }
    CHECK(decaying);
    CHECK(!c.animating());
    // Travel of a fling: v * tau, less the part below the stop speed.
    CHECK(c.y() > start + 0.8 * 2000 * c.flingTau / 2.0);
}

TEST_CASE("double tap zooms in around the point and back out") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(1000, 800);
    const double fit = c.zoom();
    const double docX = c.x() + 300 / fit, docY = c.y() + 200 / fit;
    double t = 1;
    auto tap = [&](double x, double y) {
        c.touch({{1, x, y}}, t, false);
        t += 0.05;
        c.touch({}, t, false);
        t += 0.1;
    };
    tap(300, 200);
    CHECK(!c.animating());
    tap(300, 200);
    CHECK(c.animating());
    for (int i = 0; i < 60 && c.animating(); ++i) c.advance(t += 1.0 / 60);
    CHECK(!c.animating());
    CHECK(near(c.zoom(), fit * c.doubleTapZoom, 1e-9));
    CHECK(near(c.x() + 300 / c.zoom(), docX, 1e-6));
    CHECK(near(c.y() + 200 / c.zoom(), docY, 1e-6));
    t += 1;
    tap(500, 400);
    tap(500, 400);
    for (int i = 0; i < 60 && c.animating(); ++i) c.advance(t += 1.0 / 60);
    CHECK(near(c.zoom(), fit, 1e-9));
}

TEST_CASE("continuous reading keeps double tap zoom outside the centre with the menu tap on") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(1000, 800);
    c.tapMenu = true;
    const double fit = c.zoom();
    double t = 1;
    auto tap = [&](double x, double y) {
        c.touch({{1, x, y}}, t, false);
        t += 0.05;
        Camera::Action a = c.touch({}, t, false);
        t += 0.1;
        return a;
    };
    CHECK(tap(500, 400) == Camera::Action::Menu);  // the centre opens the menu
    CHECK(tap(150, 200) == Camera::Action::None);
    tap(150, 200);
    CHECK(c.animating());
    for (int i = 0; i < 60 && c.animating(); ++i) c.advance(t += 1.0 / 60);
    CHECK(near(c.zoom(), fit * c.doubleTapZoom, 1e-9));
}

TEST_CASE("slow or moving taps are not a double tap") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(1000, 800);
    const double fit = c.zoom();
    c.touch({{1, 300, 200}}, 0, false);
    c.touch({}, 0.05, false);
    c.touch({{1, 300, 200}}, 0.6, false);  // too late
    c.touch({}, 0.65, false);
    CHECK(!c.animating());
    c.touch({{1, 300, 200}}, 0.7, false);
    c.touch({{1, 300, 260}}, 0.72, false);  // moved: a drag (it may fling, but must not zoom)
    c.touch({}, 0.74, false);
    for (double t = 0.75; t < 3 && c.animating(); t += 1.0 / 60) c.advance(t);
    CHECK(near(c.zoom(), fit));
}

TEST_CASE("cancel stops a gesture without a fling") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(400, 300);
    c.set(0, 100, 2.0);
    c.touch({{1, 200, 200}}, 0, false);
    c.touch({{1, 200, 150}}, 0.01, false);
    c.touch({}, 0.011, true);
    CHECK(!c.animating());
}

TEST_CASE("spread draws the pair (1,2) with the individual pages' tiles bit for bit") {
    const std::string content =
        "0 0 1 rg 72 72 400 200 re f 1 0 0 rg 100 350 250 180 re f 0 1 0 rg 380 500 150 150 re f";
    const std::string path = writeTemp("lpr_canvas_spread.pdf", lpr::test::makePdf(5, "Spread", 612, 792, content));
    Fixture f;
    lpr_canvas_resize(f.canvas, 800, 600);
    lpr_canvas_set_paged(f.canvas, 1);
    lpr_canvas_set_spread(f.canvas, 1);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_go_to_page(f.canvas, 1);
    int64_t t = 1'000'000'000;
    f.settle(t);
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    lpr_canvas_get_stats(f.canvas, &s);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 1);
    CHECK_EQ(s.first_visible_page, 1);
    const double z = std::min(800.0 / (612 * 2 + Layout::kGap), 600.0 / 792.0);
    CHECK(near(s.zoom, z, 1e-4));

    // The layout and view of the pair (1, 2), as the canvas framed it.
    Layout l;
    l.set(std::vector<double>(5, 612), std::vector<double>(5, 792));
    l.setSpread(true);
    const Rect slot = l.slotRect(1);
    const double viewW = 800 / z, viewH = 600 / z;
    const double vx = slot.x + (slot.w - viewW) / 2, vy = slot.y + (slot.h - viewH) / 2;
    auto toScreen = [&](const Rect& r, int* x, int* y, int* w, int* h) {
        const int x0 = int(std::round((r.x - vx) * z)), y0 = int(std::round((r.y - vy) * z));
        const int x1 = int(std::round((r.right() - vx) * z)), y1 = int(std::round((r.bottom() - vy) * z));
        *x = x0, *y = y0, *w = x1 - x0, *h = y1 - y0;
    };

    // The individual renders of the tiles of pages 1 and 2 that the pair shows, at the canvas tile edge.
    lp_context* ctx = nullptr;
    lp_context_options co;
    lp_context_options_init(&co);
    CHECK_EQ(lp_context_create(&co, &ctx), LP_OK);
    lp_document* doc = nullptr;
    CHECK_EQ(lp_document_open_file(ctx, path.c_str(), nullptr, &doc), LP_OK);
    struct Candidate {
        int page, level, tx, ty;
        int x, y, w, h;
        EnginePage bitmap;
    };
    std::vector<Candidate> candidates;
    const int T = 256;
    const int target = levelFor(z);
    const int base = std::clamp(int(std::floor(2 * std::log2(256.0 / (l.width() - 2 * Layout::kGap)))), kMinLevel,
                                kMaxLevel);
    for (int p : {1, 2}) {
        lp_page_box box;
        lp_page_box_init(&box);
        CHECK_EQ(lp_document_page_box(doc, p, &box), LP_OK);
        const Rect pr = l.page(p);
        for (int level : {base, target}) {
            const PageGrid g = pageGrid(box, 612, 792, level, T);
            for (int ty = 0; ty < g.rows; ++ty)
                for (int tx = 0; tx < g.columns; ++tx) {
                    const Rect tr = tileRect(pr, g, tx, ty, T);
                    if (!tr.intersects({vx, vy, viewW, viewH})) continue;
                    Candidate c{p, level, tx, ty, 0, 0, 0, 0, {}};
                    toScreen(tr, &c.x, &c.y, &c.w, &c.h);
                    CHECK(renderEngineTile(doc, p, box, 612, 792, level, tx, ty, T, &c.bitmap));
                    candidates.push_back(std::move(c));
                }
        }
    }
    // Every tile the pair draws is one of those individual page tiles, bit for bit, in its page's place.
    CHECK(f.rec->lastDraws.size() >= 2);
    bool sawPage1 = false, sawPage2 = false;
    std::vector<bool> seen(candidates.size(), false);
    for (const auto& d : f.rec->lastDraws) {
        const auto& tex = f.rec->textures.at(d.texture);
        bool matched = false;
        for (size_t i = 0; i < candidates.size() && !matched; ++i) {
            const Candidate& c = candidates[i];
            if (seen[i]) continue;
            if (c.x != d.x || c.y != d.y || c.w != d.w || c.h != d.h) continue;
            if (tex.w != c.bitmap.w || tex.h != c.bitmap.h) continue;
            if (tex.pixels != c.bitmap.pixels) continue;
            seen[i] = true;
            matched = true;
            if (c.page == 1) sawPage1 = true;
            if (c.page == 2) sawPage2 = true;
        }
        CHECK(matched);
    }
    CHECK(sawPage1);
    CHECK(sawPage2);
    int page1Right = -1, page2Left = 1 << 30;
    for (size_t i = 0; i < candidates.size(); ++i) {
        if (!seen[i]) continue;
        if (candidates[i].page == 1) page1Right = std::max(page1Right, candidates[i].x + candidates[i].w);
        if (candidates[i].page == 2) page2Left = std::min(page2Left, candidates[i].x);
    }
    CHECK(page1Right > 0);
    CHECK(page2Left < (1 << 30));
    CHECK(page2Left >= page1Right);
    CHECK(std::abs((page2Left - page1Right) - Layout::kGap * z) <= 2);  // the gap between the pages
    lp_document_close(doc);
    lp_context_destroy(ctx);
    std::filesystem::remove(path);
}

TEST_CASE("set_pos restores the page, point and zoom in paged mode too") {
    const std::string path =
        writeTemp("lpr_canvas_setpos.pdf", lpr::test::makePdf(4, "Pos", 612, 792, "0 g 72 72 300 20 re f"));
    Fixture f;
    lpr_canvas_resize(f.canvas, 600, 800);
    lpr_canvas_set_paged(f.canvas, 1);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_go_to_page(f.canvas, 2);
    lpr_canvas_zoom_by(f.canvas, 2.0f);
    lpr_canvas_turn(f.canvas, +1);  // step across the zoomed page: a point inside it
    int page = -1;
    float x = 0, y = 0, zoom = 0;
    CHECK_EQ(lpr_canvas_view_pos(f.canvas, &page, &x, &y, &zoom), LPR_OK);
    CHECK_EQ(page, 2);
    // Back to fit and to another page: the stored view must come back exactly.
    lpr_canvas_fit(f.canvas);
    lpr_canvas_go_to_page(f.canvas, 0);
    int p0 = -1;
    float z0 = 0;
    CHECK_EQ(lpr_canvas_view_pos(f.canvas, &p0, nullptr, nullptr, &z0), LPR_OK);
    CHECK_EQ(p0, 0);
    CHECK(z0 < zoom);
    CHECK_EQ(lpr_canvas_set_pos(f.canvas, page, x, y, zoom), LPR_OK);
    int page2 = -1;
    float x2 = 0, y2 = 0, zoom2 = 0;
    CHECK_EQ(lpr_canvas_view_pos(f.canvas, &page2, &x2, &y2, &zoom2), LPR_OK);
    CHECK_EQ(page2, page);
    CHECK(near(x2, x, 1e-3));
    CHECK(near(y2, y, 1e-3));
    CHECK(near(zoom2, zoom, 1e-3));
    std::filesystem::remove(path);
}

TEST_CASE("canvas renders tiles and composes them") {
    const std::string content = "0 0 1 rg 0 0 612 792 re f";  // every page blue
    const std::string path = writeTemp("lpr_canvas_blue.pdf", lpr::test::makePdf(20, "Blue", 612, 792, content));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    CHECK_EQ(lpr_canvas_page_count(f.canvas), 20);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    lpr_canvas_draw(f.canvas, t);
    CHECK(f.rec->fills >= 1);  // paper first, before any tile
    f.settle(t);
    CHECK(f.rec->draws > 0);
    CHECK(!f.rec->textures.empty());
    bool blue = false;
    for (auto& [id, tex] : f.rec->textures) {
        // Native order: R, G, B, A bytes on Android and Linux, B, G, R, A on Apple and Windows.
        const uint8_t* b = reinterpret_cast<const uint8_t*>(&tex.centre);
        if ((b[2] > 200 && b[0] < 50) || (b[0] > 200 && b[2] < 50)) blue = true;
    }
    CHECK(blue);
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    lpr_canvas_get_stats(f.canvas, &s);
    CHECK(s.tiles_cached > 0);
    CHECK(s.tiles_rendered >= s.tiles_cached);
    CHECK_EQ(s.first_visible_page, 0);
    std::filesystem::remove(path);
}

TEST_CASE("night mode invert reaches the backend on LCD and never on e-paper") {
    const std::string path =
        writeTemp("lpr_canvas_invert.pdf", lpr::test::makePdf(3, "Night", 612, 792, "0 g 72 72 300 20 re f"));
    Fixture f;
    lpr_canvas_resize(f.canvas, 600, 800);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    int64_t t = 1'000'000'000;
    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    d.invert = 1;
    lpr_canvas_set_display(f.canvas, &d);
    f.settle(t);
    CHECK_EQ(f.rec->invert, 1);
    CHECK_EQ(f.rec->clear, 0xFF121212u);  // night background around the pages
    // E-paper ignores invert: no night mode on e-ink.
    d.epaper = 1;
    d.invert = 1;
    lpr_canvas_set_display(f.canvas, &d);
    f.settle(t);
    CHECK_EQ(f.rec->invert, 0);
    CHECK_EQ(f.rec->clear, 0xFFFFFFFFu);
    // Back to LCD without invert.
    d.epaper = 0;
    d.invert = 0;
    lpr_canvas_set_display(f.canvas, &d);
    f.settle(t);
    CHECK_EQ(f.rec->invert, 0);
    CHECK_EQ(f.rec->clear, 0xFFE8E8ECu);
    // A shell built against the older display struct (no invert field) is accepted: invert is off.
    d.invert = 1;
    d.size = offsetof(lpr_canvas_display, invert);
    lpr_canvas_set_display(f.canvas, &d);
    f.settle(t);
    CHECK_EQ(f.rec->invert, 0);
    std::filesystem::remove(path);
}

TEST_CASE("canvas scrolls with a fling and keeps within the cache budget") {
    const std::string path =
        writeTemp("lpr_canvas_long.pdf", lpr::test::makePdf(200, "Long", 612, 792, "0 g 72 72 200 200 re f"));
    Fixture f(int64_t(6) << 20);  // 6 MiB: about 24 tiles of 256 px
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);
    // Drag upwards quickly and let go.
    float y = 500;
    const int32_t id = 7;
    for (int i = 0; i < 8; ++i) {
        float xy[2] = {400, y};
        lpr_canvas_touch(f.canvas, 1, &id, xy, t, 0);
        t += 8'000'000;
        y -= 40;
    }
    lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t, 0);
    int frames = 0;
    while ((lpr_canvas_draw(f.canvas, t) & LPR_DRAW_AGAIN) && frames < 2000) {
        t += 8'333'333;
        ++frames;
    }
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    lpr_canvas_get_stats(f.canvas, &s);
    CHECK(frames > 10);
    CHECK(s.first_visible_page > 0);
    f.settle(t);
    lpr_canvas_get_stats(f.canvas, &s);
    CHECK(s.cache_bytes <= (int64_t(6) << 20) || s.tiles_cached <= 40);
    CHECK(f.rec->destroyed > 0 || s.tiles_cached < 24);
    std::filesystem::remove(path);
}

TEST_CASE("an explicit tile_size other than 512 drives levels, budget and trim") {
    const std::string path =
        writeTemp("lpr_canvas_tile384.pdf", lpr::test::makePdf(30, "T384", 612, 792, "0 g 72 72 200 200 re f"));
    lpr_core* core = nullptr;
    lpr_canvas* canvas = nullptr;
    lpr_core_create(&core);
    lpr_canvas_options o;
    lpr_canvas_options_init(&o);
    o.threads = 2;
    o.tile_size = 384;
    o.cache_bytes = int64_t(8) << 20;
    lpr_canvas_create(core, &o, &canvas);
    auto rec = std::make_unique<Recorder>();
    Recorder* r = rec.get();
    attachBackend(canvas, std::move(rec));
    CHECK_EQ(lpr_canvas_open_file(canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(canvas, 900, 1200);
    lpr_canvas_set_paged(canvas, 1);
    int64_t t = 1'000'000'000;
    auto settle = [&] {
        for (int i = 0; i < 200; ++i) {
            waitIdle(canvas);
            t += 16'666'667;
            if (lpr_canvas_draw(canvas, t) & LPR_DRAW_AGAIN) continue;
            lpr_canvas_stats s;
            lpr_canvas_stats_init(&s);
            lpr_canvas_get_stats(canvas, &s);
            if (s.tiles_queued == 0 && s.tiles_rendering == 0) return;
        }
    };
    settle();
    int maxSide = 0;
    for (auto& [id, tex] : r->textures) maxSide = std::max({maxSide, tex.w, tex.h});
    CHECK(maxSide > 258);
    CHECK(maxSide <= 386);  // 384 + 1 px bleed per side; not the 256 fixture or 512 default
    lpr_canvas_stats before;
    lpr_canvas_stats_init(&before);
    lpr_canvas_get_stats(canvas, &before);
    CHECK(before.tiles_cached > 0);
    CHECK(before.cache_bytes <= (int64_t(8) << 20) + int64_t(2) * 386 * 386 * 4 || before.tiles_cached <= 16);
    // Zoom to a new level and trim: the new grid renders, stays in budget and trim releases tiles.
    lpr_canvas_zoom_by(canvas, 2.0f);
    settle();
    lpr_canvas_stats zoomed;
    lpr_canvas_stats_init(&zoomed);
    lpr_canvas_get_stats(canvas, &zoomed);
    CHECK(zoomed.tiles_rendered > before.tiles_rendered);
    CHECK(zoomed.cache_bytes <= (int64_t(16) << 20) || zoomed.tiles_cached <= 40);
    lpr_canvas_trim(canvas, 1);
    for (int i = 0; i < 5; ++i) {
        t += 16'666'667;
        lpr_canvas_draw(canvas, t);
    }
    lpr_canvas_stats after;
    lpr_canvas_stats_init(&after);
    lpr_canvas_get_stats(canvas, &after);
    CHECK(after.cache_bytes <= zoomed.cache_bytes);
    CHECK(r->destroyed > 0 || after.tiles_cached < zoomed.tiles_cached);
    lpr_canvas_gpu_detach(canvas, 0);
    lpr_canvas_destroy(canvas);
    lpr_core_destroy(core);
    std::filesystem::remove(path);
}

TEST_CASE("memory pressure frees what the screen does not show, and the screen comes back") {
    const std::string path =
        writeTemp("lpr_canvas_trim.pdf", lpr::test::makePdf(60, "Trim", 612, 792, "0 g 72 72 200 200 re f"));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);
    lpr_canvas_stats before;
    lpr_canvas_stats_init(&before);
    lpr_canvas_get_stats(f.canvas, &before);
    // From another thread while frames go on, as the shells do.
    std::thread pressure([&] { lpr_canvas_trim(f.canvas, 2); });
    for (int i = 0; i < 20; ++i) {
        t += 16'666'667;
        lpr_canvas_draw(f.canvas, t);
    }
    pressure.join();
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);  // the GPU part runs in a frame
    lpr_canvas_stats after;
    lpr_canvas_stats_init(&after);
    lpr_canvas_get_stats(f.canvas, &after);
    CHECK(after.cache_bytes <= before.cache_bytes);
    CHECK(f.rec->destroyed > 0);
    CHECK(after.pages_loaded <= 2);  // the pages on screen
    f.settle(t);
    lpr_canvas_stats later;
    lpr_canvas_stats_init(&later);
    lpr_canvas_get_stats(f.canvas, &later);
    CHECK(later.cache_bytes >= before.cache_bytes);  // prefetch comes again once the pressure is gone
    std::filesystem::remove(path);
}

TEST_CASE("paged camera fits a page and turns with taps and swipes") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.setPaged(true);
    c.resize(600, 1000);
    CHECK_EQ(c.page(), 0);
    CHECK(near(c.zoom(), std::min(600 / 612.0, 1000 / 792.0)));
    CHECK(near(c.x() + 300 / c.zoom(), l.page(0).x + 306));  // centred
    double t = 1;
    auto tap = [&](double x, double y) {
        c.touch({{1, x, y}}, t, false);
        t += 0.1;
        Camera::Action a = c.touch({}, t, false);
        t += 1;
        return a;
    };
    CHECK(tap(550, 500) == Camera::Action::None);  // right third: next page, no wait for a double tap
    CHECK_EQ(c.page(), 1);
    CHECK(near(c.zoom(), c.fitPageZoom()));
    CHECK(tap(50, 500) == Camera::Action::None);
    CHECK_EQ(c.page(), 0);
    CHECK(tap(50, 500) == Camera::Action::None);  // nothing before the first page
    CHECK_EQ(c.page(), 0);
    CHECK(tap(300, 500) == Camera::Action::Menu);
    CHECK_EQ(c.page(), 0);
    // A swipe to the left at fit turns forward.
    c.touch({{1, 500, 500}}, t, false);
    c.touch({{1, 400, 505}}, t + 0.05, false);
    c.touch({{1, 300, 510}}, t + 0.1, false);
    c.touch({}, t + 0.12, false);
    CHECK_EQ(c.page(), 1);
    CHECK(!c.animating());
    c.goToPage(2);
    c.turn(+1);  // last page: stays
    CHECK_EQ(c.page(), 2);
}

TEST_CASE("continuous e-paper reading opens the menu with a centre tap") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(600, 800);
    c.tapMenu = true;
    c.touch({{1, 300, 400}}, 1, false);
    CHECK(c.touch({}, 1.1, false) == Camera::Action::Menu);
    c.touch({{1, 50, 400}}, 2, false);
    CHECK(c.touch({}, 2.1, false) == Camera::Action::None);
}

TEST_CASE("continuous LCD opens the menu with a centre tap once the shell enables it") {
    const std::string path =
        writeTemp("lpr_canvas_tap_menu.pdf", lpr::test::makePdf(3, "Menu", 612, 792, "0 g 72 72 300 20 re f"));
    Fixture f;
    lpr_canvas_resize(f.canvas, 600, 800);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    int64_t t = 1'000'000'000;
    const int32_t id = 1;
    float centre[2] = {300, 400};
    auto tap = [&]() {
        lpr_canvas_touch(f.canvas, 1, &id, centre, t, 0);
        lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t + 50'000'000, 0);
        t += 1'000'000'000;
    };
    f.events.clear();
    tap();  // off by default on a continuous screen without e-paper
    CHECK(f.events.empty());
    lpr_canvas_set_tap_menu(f.canvas, 1);
    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    lpr_canvas_set_display(f.canvas, &d);  // a display change keeps the shell's request
    tap();
    CHECK_EQ(f.events.size(), size_t(1));
    CHECK_EQ(f.events[0].first, int(LPR_EVENT_MENU));
    // E-paper turns it on by itself, whatever the shell asked.
    f.events.clear();
    d.epaper = 1;
    lpr_canvas_set_display(f.canvas, &d);
    lpr_canvas_set_tap_menu(f.canvas, 0);
    tap();
    CHECK_EQ(f.events.size(), size_t(1));
    CHECK_EQ(f.events[0].first, int(LPR_EVENT_MENU));
    std::filesystem::remove(path);
}

TEST_CASE("paged camera reads a zoomed page in steps of one screen") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.setPaged(true);
    c.resize(600, 800);
    c.zoomAround(c.fitPageZoom() * 2 / c.zoom(), 0, 0);  // twice the fit, from the top left corner
    const Rect p0 = l.page(0);
    CHECK(near(c.x(), p0.x));
    CHECK(near(c.y(), p0.y));
    const double viewW = 600 / c.zoom();
    c.turn(+1);  // right
    CHECK(c.x() > p0.x + viewW * 0.5);
    CHECK(near(c.y(), p0.y));
    for (int i = 0; i < 10 && c.y() < p0.y + 1; ++i) c.turn(+1);  // across, then the next row from the left
    CHECK(near(c.x(), p0.x));
    CHECK(c.y() > p0.y);
    for (int i = 0; i < 20 && c.page() == 0; ++i) c.turn(+1);
    CHECK_EQ(c.page(), 1);  // same zoom, top left of the next page
    CHECK(near(c.x(), l.page(1).x) || l.page(1).w <= 600 / c.zoom());
    c.turn(-1);
    CHECK_EQ(c.page(), 0);  // back to the bottom right of the previous page
    CHECK(near(c.x() + 600 / c.zoom(), p0.right()));
    CHECK(near(c.y() + 800 / c.zoom(), p0.bottom()));
    // Pinch cannot go below the whole page.
    c.zoomAround(0.01, 300, 400);
    CHECK(near(c.zoom(), c.fitPageZoom()));
}

TEST_CASE("paged reading prepares a next page of another size at its own fit") {
    // A wide first page (a cover spread), then portrait pages: the second page opens at another zoom.
    const std::string path =
        writeTemp("lpr_canvas_sizes.pdf", lpr::test::makePdf(4, "Sizes", 612, 792, "0 g 72 72 300 20 re f", 1224));
    Fixture f;
    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    d.epaper = 1;
    lpr_canvas_set_display(f.canvas, &d);
    lpr_canvas_set_paged(f.canvas, 1);
    lpr_canvas_resize(f.canvas, 600, 800);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    int64_t t = 1'000'000'000;
    for (int i = 0; i < 400; ++i) {
        waitIdle(f.canvas);
        t += 16'666'667;
        if (!(lpr_canvas_draw(f.canvas, t) & LPR_DRAW_AGAIN)) break;
    }
    lpr_canvas_turn(f.canvas, 1);
    t += 16'666'667;
    const unsigned r = lpr_canvas_draw(f.canvas, t);
    CHECK(r & LPR_DRAW_PRESENT);  // ready before the turn
    std::filesystem::remove(path);
}

TEST_CASE("e-paper presents final frames only, previews while fingers move") {
    const std::string path =
        writeTemp("lpr_canvas_epaper.pdf", lpr::test::makePdf(6, "Paper", 612, 792, "0 g 72 72 300 20 re f"));
    Fixture f;
    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    d.epaper = 1;
    d.full_refresh_every = 3;
    d.text_darkness = 2;
    lpr_canvas_set_display(f.canvas, &d);
    lpr_canvas_set_paged(f.canvas, 1);
    lpr_canvas_resize(f.canvas, 600, 800);
    int64_t t = 1'000'000'000;
    CHECK(!(lpr_canvas_draw(f.canvas, t) & LPR_DRAW_PRESENT));  // no document yet: nothing to show
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    // Nothing reaches the screen until the page is sharp; then one full refresh (a new document).
    unsigned r = lpr_canvas_draw(f.canvas, t);
    CHECK(!(r & LPR_DRAW_PRESENT));
    CHECK(r & LPR_DRAW_AGAIN);
    std::vector<lpr_update> shown;
    auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            waitIdle(f.canvas);
            t += 16'666'667;
            r = lpr_canvas_draw(f.canvas, t);
            if (r & LPR_DRAW_PRESENT) shown.push_back(lpr_canvas_draw_update(r));
            if (!(r & LPR_DRAW_AGAIN)) break;
        }
    };
    run(100);
    CHECK_EQ(shown.size(), size_t(1));
    CHECK(shown[0] == LPR_UPDATE_FULL);
    CHECK(near(f.rec->gamma, 1 + 2 * 0.45, 1e-5));
    CHECK(!(r & LPR_DRAW_AGAIN));  // at rest: no more frames
    // The next page is ready before the tap: the turn shows in the very next frame.
    run(200);
    {
        const int32_t one = 1;
        float xy[2] = {580, 400};
        lpr_canvas_touch(f.canvas, 1, &one, xy, t, 0);
        lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t + 50'000'000, 0);
        t += 16'666'667;
        r = lpr_canvas_draw(f.canvas, t);
        CHECK(r & LPR_DRAW_PRESENT);
        lpr_canvas_turn(f.canvas, -1);
        run(200);
        lpr_canvas_refresh(f.canvas, 1);  // starts the count of quality updates again
        run(200);
        f.events.clear();
    }
    // Taps turn pages: each shows once, at quality, and every third is a full refresh.
    shown.clear();
    const int32_t id = 1;
    for (int k = 0; k < 3; ++k) {
        float xy[2] = {580, 400};
        lpr_canvas_touch(f.canvas, 1, &id, xy, t, 0);
        lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t + 50'000'000, 0);
        run(100);
    }
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 3);
    CHECK_EQ(shown.size(), size_t(3));
    CHECK(shown[0] == LPR_UPDATE_QUALITY);
    CHECK(shown[1] == LPR_UPDATE_QUALITY);
    CHECK(shown[2] == LPR_UPDATE_FULL);
    int pageEvents = 0;
    for (auto& [e, v] : f.events) pageEvents += e == LPR_EVENT_PAGE;
    CHECK_EQ(pageEvents, 3);
    // A pinch: fast previews, at most one per 60 ms, then one final frame after the fingers lift.
    shown.clear();
    const int32_t ids[2] = {1, 2};
    float spread = 100;
    for (int i = 0; i < 30; ++i) {
        float xy[4] = {300 - spread, 400, 300 + spread, 400};
        lpr_canvas_touch(f.canvas, 2, ids, xy, t, 0);
        spread += 5;
        t += 16'666'667;
        r = lpr_canvas_draw(f.canvas, t);
        if (r & LPR_DRAW_PRESENT) shown.push_back(lpr_canvas_draw_update(r));
    }
    const size_t previews = shown.size();
    CHECK(previews >= 5);
    CHECK(previews <= 9);  // 30 frames of 16.7 ms = 500 ms
    for (lpr_update u : shown) CHECK(u == LPR_UPDATE_FAST);
    lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t, 0);
    run(400);
    CHECK_EQ(shown.size(), previews + 1);
    CHECK(shown.back() == LPR_UPDATE_QUALITY || shown.back() == LPR_UPDATE_FULL);
    // A centre tap asks for the menu; closing it asks for a full refresh of the same view.
    f.events.clear();
    float centre[2] = {300, 400};
    lpr_canvas_touch(f.canvas, 1, &id, centre, t, 0);
    lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t + 50'000'000, 0);
    CHECK_EQ(f.events.size(), size_t(1));
    CHECK_EQ(f.events[0].first, int(LPR_EVENT_MENU));
    shown.clear();
    lpr_canvas_refresh(f.canvas, 1);
    run(10);
    CHECK_EQ(shown.size(), size_t(1));
    CHECK(shown[0] == LPR_UPDATE_FULL);
    // Without a panel interface a full refresh is a flash: one black frame, then the page 200 ms later.
    d.full_refresh_flash = 1;
    lpr_canvas_set_display(f.canvas, &d);
    run(100);  // the display change itself presents again
    shown.clear();
    lpr_canvas_refresh(f.canvas, 1);
    t += 16'666'667;
    r = lpr_canvas_draw(f.canvas, t);
    CHECK(r & LPR_DRAW_PRESENT);
    CHECK(lpr_canvas_draw_update(r) == LPR_UPDATE_FULL);
    CHECK_EQ(f.rec->clear, 0xFF000000u);
    CHECK_EQ(f.rec->draws, 0);
    const int64_t flashed = t;
    int64_t pageAt = 0;
    for (int i = 0; i < 60 && !pageAt; ++i) {
        t += 16'666'667;
        r = lpr_canvas_draw(f.canvas, t);
        if (r & LPR_DRAW_PRESENT) pageAt = t;
    }
    CHECK(pageAt - flashed >= 200'000'000);
    CHECK(lpr_canvas_draw_update(r) == LPR_UPDATE_QUALITY);
    CHECK(f.rec->draws > 0);
    CHECK(f.rec->clear != 0xFF000000u);
    std::filesystem::remove(path);
}

TEST_CASE("a PDF with nested PostScript if/ifelse functions loads and renders") {
    // Reported upstream (SecureCMD/laminapdf#15): Chrome and Edge write gradient shading functions
    // (FunctionType 4) with nested if/ifelse. Procedures compiled on their own were inlined without
    // relocating their jumps, which turned them into loops. The file is the reporter's attachment.
    const std::string path = std::string(LPR_TESTDATA_DIR) + "/pdfs/ps-nested-ifelse.pdf";
    lpr_core* core = nullptr;
    lpr_canvas* canvas = nullptr;
    lpr_core_create(&core);
    lpr_canvas_options o;
    lpr_canvas_options_init(&o);
    o.threads = 2;
    o.tile_size = 256;
    lpr_canvas_create(core, &o, &canvas);
    attachBackend(canvas, std::make_unique<Recorder>());
    lpr_canvas_resize(canvas, 600, 800);
    std::atomic<bool> done{false};
    std::atomic<int> status{-1};
    std::thread worker([&] {
        status = lpr_canvas_open_file(canvas, path.c_str(), nullptr);
        if (status == LPR_OK) {
            int64_t t = 1'000'000'000;
            for (int i = 0; i < 20; ++i) {
                waitIdle(canvas);
                t += 16'666'667;
                if (!(lpr_canvas_draw(canvas, t) & LPR_DRAW_AGAIN)) {
                    waitIdle(canvas);
                    if (!(lpr_canvas_draw(canvas, t + 16'666'667) & LPR_DRAW_AGAIN)) break;
                }
            }
        }
        done = true;
    });
    for (int i = 0; i < 500 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const bool finished = done.load();
    if (finished)
        worker.join();
    else
        worker.detach();  // a stuck load must not block the test process on the canvas lock
    CHECK(finished);
    if (finished) {
        CHECK_EQ(status.load(), LPR_OK);
        CHECK_EQ(lpr_canvas_page_count(canvas), 1);
        lpr_canvas_gpu_detach(canvas, 0);
        lpr_canvas_destroy(canvas);
        lpr_core_destroy(core);
    }
}

TEST_CASE("a protected document rejects wrong passwords and opens on retry, replacing the document") {
    const std::string plain = writeTemp("lpr_canvas_plain.pdf", lpr::test::makePdf(3, "Plain", 612, 792, "0 g 72 72 200 20 re f"));
    const std::string encrypted = std::string(LPR_TESTDATA_DIR) + "/pdfs/lamina-test-encrypted.pdf";
    Fixture f;
    lpr_canvas_resize(f.canvas, 600, 800);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, plain.c_str(), nullptr), LPR_OK);
    CHECK_EQ(lpr_canvas_page_count(f.canvas), 3);
    // No password and a wrong password: the password status, and the open document stays as it was.
    CHECK_EQ(lpr_canvas_open_file(f.canvas, encrypted.c_str(), nullptr), LPR_ERR_PASSWORD);
    CHECK_EQ(lpr_canvas_page_count(f.canvas), 3);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, encrypted.c_str(), "not-it"), LPR_ERR_PASSWORD);
    CHECK_EQ(lpr_canvas_page_count(f.canvas), 3);
    // The right password on the same canvas opens it and replaces the previous document.
    CHECK_EQ(lpr_canvas_open_file(f.canvas, encrypted.c_str(), "secret"), LPR_OK);
    CHECK_EQ(lpr_canvas_page_count(f.canvas), 30);
    int64_t t = 1'000'000'000;
    f.settle(t);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 0);
    // Outline and remembered view work as on any other document.
    lpr_outline* o = nullptr;
    CHECK_EQ(lpr_canvas_outline(f.canvas, &o), LPR_OK);
    CHECK(lpr_outline_count(o) >= 30);
    lpr_outline_close(o);
    lpr_canvas_set_paged(f.canvas, 1);
    CHECK_EQ(lpr_canvas_set_pos(f.canvas, 7, 0, 0, 0), LPR_OK);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 7);
    // Opening another document replaces it again.
    CHECK_EQ(lpr_canvas_open_file(f.canvas, plain.c_str(), nullptr), LPR_OK);
    CHECK_EQ(lpr_canvas_page_count(f.canvas), 3);
    std::filesystem::remove(plain);
}

TEST_CASE("contents: the outline with its targets, going to a section and the section being read") {
    using lpr::test::OutlineSpec;
    const std::vector<OutlineSpec> items = {
        {"Intro", 0, 0, 792, true, ""}, {"Part A", 0, 2, NAN, true, ""},   {"A.1", 1, 2, 396, true, ""},
        {"A.2", 1, 4, 692, true, ""},   {"Part B", 0, 6, NAN, false, "b"}, {"B.1", 1, 7, 500, true, ""},
    };
    const std::string path = writeTemp("lpr_canvas_outline.pdf", lpr::test::makePdfWithOutline(10, items));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    lpr_outline* o = nullptr;
    CHECK_EQ(lpr_canvas_outline(f.canvas, &o), LPR_OK);
    CHECK_EQ(lpr_outline_count(o), 6);
    lpr_outline_item it;
    lpr_outline_item_init(&it);
    CHECK_EQ(lpr_outline_get(o, 0, &it), LPR_OK);
    CHECK_EQ(std::string(it.title), "Intro");
    CHECK_EQ(std::string(it.label), "1");
    CHECK_EQ(it.page, 0);
    CHECK(near(it.y, 0));
    CHECK_EQ(lpr_outline_get(o, 1, &it), LPR_OK);
    CHECK_EQ(it.child_count, 2);
    CHECK_EQ(it.open, 1);
    CHECK_EQ(it.depth, 0);
    CHECK_EQ(lpr_outline_get(o, 2, &it), LPR_OK);
    CHECK_EQ(it.parent, 1);
    CHECK_EQ(it.depth, 1);
    CHECK_EQ(it.page, 2);
    CHECK(near(it.y, 0.5, 1e-4));
    CHECK_EQ(lpr_outline_get(o, 4, &it), LPR_OK);  // a named destination
    CHECK_EQ(std::string(it.title), "Part B");
    CHECK_EQ(it.open, 0);
    CHECK_EQ(it.page, 6);
    CHECK_EQ(std::string(it.label), "7");
    CHECK_EQ(lpr_outline_get(o, 6, &it), LPR_ERR_ARGUMENT);

    // Continuous: the section whose start is above a quarter of the screen.
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), 0);
    lpr_canvas_go_to(f.canvas, 2, 0.5f);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 2);
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), 2);
    lpr_canvas_go_to(f.canvas, 4, 100.0f / 792);
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), 3);
    lpr_canvas_go_to_page(f.canvas, 5);  // still within A.2
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), 3);
    lpr_canvas_go_to(f.canvas, 7, 292.0f / 792);
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), 5);
    lpr_canvas_go_to_page(f.canvas, 0);
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), 0);

    // Paged: everything on the page on screen counts as read.
    lpr_canvas_set_paged(f.canvas, 1);
    lpr_canvas_go_to_page(f.canvas, 2);
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), 2);
    lpr_canvas_go_to(f.canvas, 3, 0.9f);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 3);
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), 2);

    // An outline outlives its document but no longer tracks.
    const std::string plain = writeTemp("lpr_canvas_plain.pdf", lpr::test::makePdf(3));
    CHECK_EQ(lpr_canvas_open_file(f.canvas, plain.c_str(), nullptr), LPR_OK);
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), -1);
    lpr_outline_close(o);
    CHECK_EQ(lpr_canvas_outline(f.canvas, &o), LPR_OK);  // a document without an outline
    CHECK_EQ(lpr_outline_count(o), 0);
    CHECK_EQ(lpr_canvas_outline_current(f.canvas, o), -1);
    lpr_outline_close(o);
    std::filesystem::remove(path);
    std::filesystem::remove(plain);
}
