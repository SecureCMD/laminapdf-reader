// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <laminapdf_reader/canvas.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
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
        uint32_t centre;  // pixel at the centre, as stored
    };
    std::map<uint32_t, Texture> textures;
    uint32_t next = 1;
    int frames = 0, fills = 0, draws = 0, destroyed = 0;
    uint32_t createTexture(int w, int h, const void* px) override {
        const auto* p = static_cast<const uint32_t*>(px);
        textures[next] = {w, h, p[size_t(h / 2) * size_t(w) + size_t(w / 2)]};
        return next++;
    }
    void destroyTexture(uint32_t t) override {
        textures.erase(t);
        ++destroyed;
    }
    void contextLost() override { textures.clear(); }
    void begin(int, int, uint32_t) override {
        ++frames;
        fills = draws = 0;
    }
    void fillRect(int, int, int, int, uint32_t) override { ++fills; }
    void drawTexture(uint32_t t, int, int, int, int) override {
        CHECK(textures.count(t) == 1);
        ++draws;
    }
    void end() override {}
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
    explicit Fixture(int64_t cacheBytes = 0) {
        lpr_core_create(&core);
        lpr_canvas_options o;
        lpr_canvas_options_init(&o);
        o.threads = 2;
        o.tile_size = 256;
        o.cache_bytes = cacheBytes;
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
            if (!lpr_canvas_draw(canvas, t)) {
                waitIdle(canvas);
                lpr_canvas_stats s;
                lpr_canvas_stats_init(&s);
                lpr_canvas_get_stats(canvas, &s);
                if (s.tiles_queued == 0 && s.tiles_rendering == 0) {
                    t += 16'666'667;
                    if (!lpr_canvas_draw(canvas, t)) return;
                }
            }
        }
    }
};

}  // namespace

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
    while (lpr_canvas_draw(f.canvas, t) && frames < 2000) {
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
