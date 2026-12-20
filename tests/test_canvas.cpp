// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <laminapdf_reader/canvas.h>

#include <array>
#include <atomic>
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
#include "core_internal.h"
#include "layout.h"
#include "pdf_fixture.h"
#include "tiles.h"

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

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
    float gamma = 1, saturation = 1;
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
    uint32_t clear = 0;
    void begin(int, int, uint32_t argb) override {
        clear = argb;
        ++frames;
        fills = draws = triangles = 0;
        drawn.clear();
    }
    int triangles = 0;  // drawTriangles calls this frame
    uint32_t lastInk = 0;
    bool lastDarken = false;
    void drawTriangles(const float*, int vertices, uint32_t argb, bool darken) override {
        CHECK(vertices >= 3 && vertices % 3 == 0);
        ++triangles;
        lastInk = argb;
        lastDarken = darken;
    }
    uint32_t lastFill = 0;
    void fillRect(int, int, int, int, uint32_t argb) override {
        ++fills;
        lastFill = argb;
    }
    int blends = 0;
    uint32_t lastBlend = 0;
    void blendRect(int, int, int, int, uint32_t argb) override {
        ++blends;
        lastBlend = argb;
    }
    struct Drawn {
        uint32_t texture;
        int x, y, w, h;
    };
    std::vector<Drawn> drawn;  // this frame's textures, in order
    void drawTexture(uint32_t t, int x, int y, int w, int h) override {
        CHECK(textures.count(t) == 1);
        ++draws;
        drawn.push_back({t, x, y, w, h});
    }
    void setTone(float g, float s) override {
        gamma = g;
        saturation = s;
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
    std::vector<std::pair<int, int>> events;  // kind, value
    explicit Fixture(int64_t cacheBytes = 0, const char* cacheDir = nullptr) {
        lpr_core_options co;
        lpr_core_options_init(&co);
        co.cache_dir = cacheDir;
        co.font_dir = LPR_TEST_FONT_DIR;
        lpr_core_create_with(&co, &core);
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

TEST_CASE("layout stacks pages centred") {
    Layout l = threePages();
    CHECK_EQ(l.count(), 3);
    CHECK(near(l.width(), 612 + 2 * Layout::kGap));
    CHECK(near(l.page(1).x, Layout::kGap + 106));
    CHECK(near(l.page(1).y, Layout::kGap * 2 + 792));
    CHECK(near(l.height(), 792 + 300 + 792 + 4 * Layout::kGap));
    int a, b;
    l.pagesIn({0, 0, 1, 20}, &a, &b);
    CHECK_EQ(a, 0);
    CHECK_EQ(b, 0);
    l.pagesIn({0, 0, 1, 10}, &a, &b);  // the top margin only
    CHECK(a > b);
    l.pagesIn({0, 800, 1, 400}, &a, &b);
    CHECK_EQ(a, 0);
    CHECK_EQ(b, 2);
    l.pagesIn({0, 805, 1, 5}, &a, &b);  // the gap between pages 0 and 1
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

TEST_CASE("fit keeps the place being read, and a width change keeps the page fitted") {
    Layout l = threePages();
    Camera c;
    c.setLayout(&l);
    c.resize(1000, 800);
    const double fit = c.zoom();
    // Zoomed in further down the document: fit comes back to the width around the same point.
    c.set(100, 900, 2 * fit);
    const double docY = c.y() + 400 / c.zoom();
    c.fitWidthKeeping(0.5);
    CHECK(near(c.zoom(), fit));
    CHECK(near(c.x(), 0));
    CHECK(near(c.y() + 400 / c.zoom(), docY, 1e-6));
    // A narrower view (a sidebar opens) at fit width: fitted again, the top line stays.
    const double top = c.y();
    c.resize(700, 800);
    CHECK(near(c.zoom(), 700 / l.width()));
    CHECK(near(c.y(), top, 1e-6));
    // Not at fit width: the zoom stays.
    c.set(0, top, 2 * c.zoom());
    const double z = c.zoom();
    c.resize(1000, 800);
    CHECK(near(c.zoom(), z));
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

TEST_CASE("the area around the pages takes the theme's colour") {
    const std::string path =
        writeTemp("lpr_canvas_theme.pdf", lpr::test::makePdf(3, "Theme", 612, 792, "0 g 72 72 200 200 re f"));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);
    CHECK_EQ(f.rec->clear, 0xFFE7EAEFu);  // the light default
    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    d.background = 0x0C0F14;  // alpha is implied
    lpr_canvas_set_display(f.canvas, &d);
    t += 16'666'667;
    CHECK((lpr_canvas_draw(f.canvas, t) & LPR_DRAW_PRESENT) != 0);  // drawn again at once
    CHECK_EQ(f.rec->clear, 0xFF0C0F14u);
    std::filesystem::remove(path);
}

TEST_CASE("the file's own wishes and whether it changed on disk") {
    lpr::test::FixtureExtras extras;
    extras.catalog = "/PageLayout /TwoPageRight /ViewerPreferences << /Direction /R2L /DisplayDocTitle true >>";
    std::string bytes = lpr::test::makePdfPages({lpr::test::FixturePage{}, lpr::test::FixturePage{}}, 612, 792, extras);
    // A title in the information dictionary, added after the fact (the engine repairs the offsets).
    const std::string info = "<< /Title (Wishes) >>";
    {
        const size_t at = bytes.rfind("trailer");
        const size_t root = bytes.find("/Root 1 0 R", at);
        bytes.replace(root, 11, "/Root 1 0 R /Info 99 0 R");
        bytes.insert(bytes.rfind("xref\n0 "), "99 0 obj\n" + info + "\nendobj\n");
    }
    const std::string path = writeTemp("lpr_canvas_prefs.pdf", bytes);
    Fixture f;
    lpr_document_prefs p;
    lpr_document_prefs_init(&p);
    CHECK_EQ(lpr_canvas_document_prefs(f.canvas, &p), 0);
    CHECK_EQ(p.spreads, -1);
    CHECK_EQ(lpr_canvas_file_state(f.canvas), LPR_FILE_UNKNOWN);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    CHECK_EQ(lpr_canvas_document_prefs(f.canvas, &p), 1);
    CHECK_EQ(p.right_to_left, 1);
    CHECK_EQ(p.spreads, 2);
    CHECK_EQ(p.show_title, 1);
    CHECK_EQ(std::string(p.title), "Wishes");
    CHECK_EQ(lpr_canvas_file_state(f.canvas), LPR_FILE_UNCHANGED);
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        out << "\n% appended\n";
    }
    CHECK_EQ(lpr_canvas_file_state(f.canvas), LPR_FILE_CHANGED);
    std::filesystem::remove(path);
    CHECK_EQ(lpr_canvas_file_state(f.canvas), LPR_FILE_MISSING);
}

TEST_CASE("night and sepia pages: the engine draws them, the sheet under the tiles matches") {
    const std::string path = writeTemp("lpr_canvas_look.pdf", lpr::test::makePdf(2, "Look", 612, 792, ""));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);
    auto all = [&](auto pred) {
        bool any = false;
        for (auto& [id, tex] : f.rec->textures) {
            if (!pred(tex.centre)) return false;
            any = true;
        }
        return any;
    };
    auto rgb = [](uint32_t p, int shift) { return int(p >> shift & 0xFF); };
    CHECK(all([](uint32_t p) { return (p & 0xFFFFFF) == 0xFFFFFF; }));
    CHECK_EQ(f.rec->lastFill, 0xFFFFFFFFu);

    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    d.night = 1;
    lpr_canvas_set_display(f.canvas, &d);
    f.settle(t);
    CHECK(all([&](uint32_t p) { return rgb(p, 0) < 0x20 && rgb(p, 8) < 0x20 && rgb(p, 16) < 0x20; }));
    CHECK_EQ(f.rec->lastFill, 0xFF000000u);

    d.night = 0;
    d.paper = 0xF4ECD8;  // sepia: every channel scaled, so the order of the bytes does not matter here
    lpr_canvas_set_display(f.canvas, &d);
    f.settle(t);
    CHECK(all([&](uint32_t p) {
        const int a = rgb(p, 0), b = rgb(p, 8), c = rgb(p, 16);
        return std::abs(b - 0xEC) <= 2 && ((std::abs(a - 0xF4) <= 2 && std::abs(c - 0xD8) <= 2) ||
                                           (std::abs(a - 0xD8) <= 2 && std::abs(c - 0xF4) <= 2));
    }));
    CHECK_EQ(f.rec->lastFill, 0xFFF4ECD8u);
    std::filesystem::remove(path);
}

TEST_CASE("colour panel: the engine strengthens the colours, and switching it off brings them back") {
    const std::string path =
        writeTemp("lpr_canvas_panel.pdf", lpr::test::makePdf(1, "Panel", 612, 792, "0.55 0.3 0.7 rg 0 0 612 792 re f"));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);
    // How far apart the channels are: the colour's strength.
    auto spread = [](uint32_t p) {
        const int a = int(p & 0xFF), b = int(p >> 8 & 0xFF), c = int(p >> 16 & 0xFF);
        return std::max({a, b, c}) - std::min({a, b, c});
    };
    auto every = [&](auto pred) {
        bool any = false;
        for (auto& [id, tex] : f.rec->textures) {
            if (!pred(tex.centre)) return false;
            any = true;
        }
        return any;
    };
    const int file = 179 - 77;
    CHECK(every([&](uint32_t p) { return std::abs(spread(p) - file) <= 3; }));

    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    d.color_panel = 1;
    lpr_canvas_set_display(f.canvas, &d);
    f.settle(t);
    CHECK(every([&](uint32_t p) { return spread(p) > file + 10; }));

    d.color_panel = 0;
    lpr_canvas_set_display(f.canvas, &d);
    f.settle(t);
    CHECK(every([&](uint32_t p) { return std::abs(spread(p) - file) <= 3; }));
    std::filesystem::remove(path);
}

namespace {

// Ink annotations of a page of a file, read with the engine.
int inkCount(lpr_core* core, const std::string& path, int page = 0) {
    lp_document* doc = nullptr;
    if (lp_document_open_file(lpr_core_engine(core), path.c_str(), nullptr, &doc) != LP_OK) return -1;
    lp_load_options lo;
    lp_load_options_init(&lo);
    lp_page* p = nullptr;
    lp_annots* a = nullptr;
    int n = 0;
    if (lp_page_load(doc, page, &lo, &p) == LP_OK && lp_page_annots(p, &a) == LP_OK) {
        for (int i = 0; i < lp_annots_count(a); ++i) {
            lp_annot an;
            lp_annot_init(&an);
            if (lp_annots_get(a, i, &an) == LP_OK && an.type && std::string(an.type) == "Ink") ++n;
        }
    }
    if (a) lp_annots_close(a);
    if (p) lp_page_close(p);
    lp_document_close(doc);
    return n;
}

// A stroke of the stylus from (x0, y0) to (x1, y1) in pixels, in steps.
void stroke(lpr_canvas* c, float x0, float y0, float x1, float y1, int eraser = 0, bool lift = true) {
    const int steps = 20;
    for (int i = 0; i <= steps; ++i) {
        const float f = float(i) / steps;
        const auto phase = i == 0 ? LPR_STYLUS_DOWN : LPR_STYLUS_MOVE;
        CHECK_EQ(lpr_canvas_stylus(c, phase, x0 + (x1 - x0) * f, y0 + (y1 - y0) * f, 0.6f, eraser, 0), 1);
    }
    if (lift) lpr_canvas_stylus(c, LPR_STYLUS_UP, x1, y1, 0.6f, eraser, 0);
}

// The rectangles of the ink annotations of a page of a file, in the page's own space.
std::vector<std::array<double, 4>> inkRects(lpr_core* core, const std::string& path, int page = 0) {
    std::vector<std::array<double, 4>> out;
    lp_document* doc = nullptr;
    if (lp_document_open_file(lpr_core_engine(core), path.c_str(), nullptr, &doc) != LP_OK) return out;
    lp_load_options lo;
    lp_load_options_init(&lo);
    lp_page* p = nullptr;
    lp_annots* a = nullptr;
    if (lp_page_load(doc, page, &lo, &p) == LP_OK && lp_page_annots(p, &a) == LP_OK) {
        for (int i = 0; i < lp_annots_count(a); ++i) {
            lp_annot an;
            lp_annot_init(&an);
            if (lp_annots_get(a, i, &an) == LP_OK && an.type && std::string(an.type) == "Ink") {
                out.push_back(
                    {std::min(an.x0, an.x1), std::min(an.y0, an.y1), std::max(an.x0, an.x1), std::max(an.y0, an.y1)});
            }
        }
    }
    if (a) lp_annots_close(a);
    if (p) lp_page_close(p);
    lp_document_close(doc);
    return out;
}

int64_t fileSize(const std::string& path) {
    return int64_t(std::filesystem::file_size(path));
}

}  // namespace

TEST_CASE("ink: a stylus stroke becomes an ink annotation, shown at once, undone, redone and saved") {
    const std::string path = writeTemp("lpr_canvas_ink.pdf", lpr::test::makePdf(2, "Ink", 612, 792, ""));
    const std::string bytes = [&] {
        std::ifstream f(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    }();
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);

    // No tool: the stylus is a finger, the shell sends it on as a touch.
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_DOWN, 300, 200, 0.5f, 0, 0), 0);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas), 0u);

    char first[65];
    CHECK_EQ(lpr_canvas_fingerprint(f.canvas, first), 1);
    lpr_canvas_set_tool(f.canvas, LPR_TOOL_PEN, nullptr);
    stroke(f.canvas, 300, 200, 500, 260, 0, false);
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK_EQ(f.rec->triangles, 1);          // the stroke under the stylus
    CHECK_EQ(f.rec->lastInk, 0xFF000000u);  // black pen
    CHECK(!f.rec->lastDarken);
    lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 500, 260, 0.6f, 0, 0);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas), unsigned(LPR_EDIT_CAN_UNDO | LPR_EDIT_DIRTY));
    CHECK(!f.events.empty() && f.events.back() == std::make_pair(int(LPR_EVENT_EDIT), 0));
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK_EQ(f.rec->triangles, 1);  // still drawn while the page is drawn again with it
    f.settle(t);
    t += 16'666'667;
    lpr_canvas_refresh(f.canvas, 0);
    lpr_canvas_draw(f.canvas, t);
    CHECK_EQ(f.rec->triangles, 0);  // the page shows it now
    CHECK(f.rec->draws > 0);

    lpr_canvas_undo(f.canvas);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas) & (LPR_EDIT_CAN_UNDO | LPR_EDIT_CAN_REDO), unsigned(LPR_EDIT_CAN_REDO));
    lpr_canvas_redo(f.canvas);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas) & (LPR_EDIT_CAN_UNDO | LPR_EDIT_CAN_REDO), unsigned(LPR_EDIT_CAN_UNDO));
    f.settle(t);

    // Saved in place: the file's bytes stay, the edit is appended.
    CHECK_EQ(lpr_canvas_save(f.canvas, path.c_str()), LPR_OK);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas) & LPR_EDIT_DIRTY, 0u);
    CHECK(fileSize(path) > int64_t(bytes.size()));
    {
        std::ifstream in(path, std::ios::binary);
        std::string head(bytes.size(), '\0');
        in.read(head.data(), std::streamsize(head.size()));
        CHECK(head == bytes);
    }
    CHECK_EQ(inkCount(f.core, path), 1);
    CHECK_EQ(inkCount(f.core, path, 1), 0);
    // The saved file has another identity, which the open document gives from now on (the shells move the
    // recent entry to it, or the next opening would not know the file).
    auto fileFingerprint = [&] {
        lpr_document_summary sum;
        lpr_document_summary_init(&sum);
        CHECK_EQ(lpr_summarize_file(f.core, path.c_str(), nullptr, &sum), LPR_OK);
        return std::string(sum.fingerprint);
    };
    char live[65];
    CHECK_EQ(lpr_canvas_fingerprint(f.canvas, live), 1);
    CHECK(std::string(live) != first);
    CHECK_EQ(std::string(live), fileFingerprint());
#ifndef _WIN32
    // Appended through a descriptor too.
    stroke(f.canvas, 300, 300, 500, 300);
    {
        const int fd = ::open(path.c_str(), O_RDWR);
        CHECK(fd >= 0);
        CHECK_EQ(lpr_canvas_save_fd(f.canvas, fd, 1), LPR_OK);
        ::close(fd);
    }
    CHECK_EQ(lpr_canvas_fingerprint(f.canvas, live), 1);
    CHECK_EQ(std::string(live), fileFingerprint());
    CHECK_EQ(inkCount(f.core, path), 2);
#endif
    std::filesystem::remove(path);
}

TEST_CASE("ink: the highlighter darkens, the eraser removes strokes and undo brings them back") {
    const std::string path = writeTemp("lpr_canvas_erase.pdf", lpr::test::makePdf(1, "Erase", 612, 792, ""));
    const std::string copy = (std::filesystem::temp_directory_path() / "lpr_canvas_erase_copy.pdf").string();
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);

    lpr_canvas_set_tool(f.canvas, LPR_TOOL_HIGHLIGHTER, nullptr);
    stroke(f.canvas, 300, 150, 500, 150, 0, false);
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK(f.rec->lastDarken);
    lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 500, 150, 0.6f, 0, 0);
    lpr_canvas_set_tool(f.canvas, LPR_TOOL_PEN, nullptr);
    stroke(f.canvas, 300, 300, 500, 300);
    f.settle(t);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 2);

    // The pen's eraser end across the pen stroke only.
    stroke(f.canvas, 400, 280, 400, 320, 1);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 1);
    // Off every stroke: nothing.
    lpr_canvas_set_tool(f.canvas, LPR_TOOL_ERASER, nullptr);
    stroke(f.canvas, 400, 450, 420, 450);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 1);

    lpr_canvas_undo(f.canvas);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 2);
    std::filesystem::remove(path);
    std::filesystem::remove(copy);
}

TEST_CASE("ink: taps, odd samples, long strokes, a tool changed or the document closed mid-stroke") {
    const std::string path = writeTemp("lpr_canvas_ink_edges.pdf", lpr::test::makePdf(2, "Edges", 612, 792, ""));
    const std::string copy = (std::filesystem::temp_directory_path() / "lpr_canvas_ink_edges_copy.pdf").string();
    Fixture f;
    // No document: nothing happens, nothing breaks.
    lpr_canvas_set_tool(f.canvas, LPR_TOOL_PEN, nullptr);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_DOWN, 10, 10, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 10, 10, 0.5f, 0, 0), 1);
    lpr_canvas_undo(f.canvas);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas), 0u);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_ERR_ARGUMENT);

    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);

    // A tap is a dot.
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_DOWN, 400, 200, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 400, 200, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 1);

    // Begun off every page (the gap at the left): no stroke, the rest of it is still the stylus's.
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_DOWN, 2, 200, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 400, 250, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 400, 260, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 1);

    // Samples that are not numbers are dropped; pressure out of range is clamped; no pressure is full width.
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_DOWN, 300, 300, 7.f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, NAN, 310, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 350, INFINITY, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 360, 320, NAN, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 380, 330, -1.f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 400, 340, -1.f, 0, 0), 1);
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 2);

    // A long stroke: thousands of samples, back and forth.
    f.settle(t);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_DOWN, 300, 400, 0.5f, 0, 0), 1);
    for (int i = 0; i < 6000; ++i) {
        lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 300 + float(i % 200), 400 + float(i / 200), 0.5f, 0, 0);
    }
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK_EQ(f.rec->triangles, 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 300, 430, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 3);

    // Cancelled (a palm, a second finger): no stroke.
    stroke(f.canvas, 300, 500, 400, 500, 0, false);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_CANCEL, 400, 500, 0.5f, 0, 0), 1);
    // The tool changed mid-stroke: that stroke ends with nothing; the rest of it is not drawn.
    stroke(f.canvas, 300, 520, 400, 520, 0, false);
    lpr_canvas_set_tool(f.canvas, LPR_TOOL_HIGHLIGHTER, nullptr);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 450, 520, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 450, 520, 0.5f, 0, 0), 1);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 3);

    // A new stroke after undo drops what could be redone.
    lpr_canvas_undo(f.canvas);
    CHECK(lpr_canvas_edit_state(f.canvas) & LPR_EDIT_CAN_REDO);
    stroke(f.canvas, 300, 150, 400, 150);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas) & LPR_EDIT_CAN_REDO, 0u);

    // Undo after a save, then saved again: the removal is saved too.
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 3);
    lpr_canvas_undo(f.canvas);
    CHECK(lpr_canvas_edit_state(f.canvas) & LPR_EDIT_DIRTY);
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    CHECK_EQ(inkCount(f.core, copy), 2);
    f.settle(t);

    // The document closed (or another opened) mid-stroke: the rest of the stroke is ignored, nothing to undo.
    stroke(f.canvas, 300, 200, 400, 220, 0, false);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 420, 230, 0.5f, 0, 0);
    lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 420, 230, 0.5f, 0, 0);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas) & (LPR_EDIT_CAN_UNDO | LPR_EDIT_DIRTY), 0u);
    f.settle(t);
    std::filesystem::remove(path);
    std::filesystem::remove(copy);
}

TEST_CASE("ink: on a turned page and on a cropped page, the stroke is saved where it was drawn") {
    const std::string copy = (std::filesystem::temp_directory_path() / "lpr_canvas_ink_space_copy.pdf").string();
    auto drawAndSave = [&](const std::string& path, float x0, float y0, float x1, float y1) {
        Fixture f;
        CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
        lpr_canvas_resize(f.canvas, 800, 600);
        int64_t t = 1'000'000'000;
        f.settle(t);
        lpr_canvas_set_tool(f.canvas, LPR_TOOL_PEN, nullptr);
        stroke(f.canvas, x0, y0, x1, y1);
        CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
        auto rects = inkRects(f.core, copy);
        CHECK_EQ(rects.size(), size_t(1));
        return rects.empty() ? std::array<double, 4>{} : rects[0];
    };
    // Turned a quarter clockwise: shown 792 x 612 at the width of the screen (about 0.98 pixels a point, 12 points
    // of gap around). Across the top of what is shown is up the page's left edge: x small, y growing.
    {
        lpr::test::FixtureExtras extras;
        extras.page = "/Rotate 90";
        const std::string path =
            writeTemp("lpr_canvas_ink_turned.pdf", lpr::test::makePdfPages({{}}, 612, 792, extras));
        const auto r = drawAndSave(path, 110, 60, 210, 60);
        CHECK(r[2] - r[0] < 15);  // narrow across x
        CHECK(r[3] - r[1] > 90);  // long along y
        CHECK(std::abs((r[0] + r[2]) / 2 - 49) < 6);
        CHECK(std::abs(r[1] - 100) < 8);
        CHECK(std::abs(r[3] - 202) < 8);
        std::filesystem::remove(path);
    }
    // Cropped to [100 200 500 700]: shown 400 x 500 (about 1.89 pixels a point); the shown corner is (100, 700).
    {
        lpr::test::FixtureExtras extras;
        extras.page = "/CropBox [100 200 500 700]";
        const std::string path =
            writeTemp("lpr_canvas_ink_cropped.pdf", lpr::test::makePdfPages({{}}, 612, 792, extras));
        const auto r = drawAndSave(path, 122.6f, 117, 311, 117);
        CHECK(std::abs(r[0] - 153) < 6);
        CHECK(std::abs(r[2] - 253) < 6);
        CHECK(std::abs((r[1] + r[3]) / 2 - 650) < 6);
        std::filesystem::remove(path);
    }
    std::filesystem::remove(copy);
}

TEST_CASE("ink: strokes, erasing, undo and saving on one thread while another draws the frames") {
    const std::string path = writeTemp("lpr_canvas_ink_threads.pdf", lpr::test::makePdf(3, "Threads", 612, 792, ""));
    const std::string copy = (std::filesystem::temp_directory_path() / "lpr_canvas_ink_threads_copy.pdf").string();
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);
    std::atomic<bool> done{false};
    std::thread compositor([&] {
        int64_t ft = t;
        while (!done.load()) {
            ft += 16'666'667;
            lpr_canvas_draw(f.canvas, ft);
        }
    });
    // The UI thread: strokes on the pages shown, some erased, undone and redone, saved now and then; the camera
    // moves between them.
    for (int round = 0; round < 12; ++round) {
        lpr_canvas_set_tool(f.canvas, round % 3 == 2 ? LPR_TOOL_HIGHLIGHTER : LPR_TOOL_PEN, nullptr);
        for (int k = 0; k < 4; ++k) {
            const float y = 100 + float(k) * 100;
            const float steps = 30;
            lpr_canvas_stylus(f.canvas, LPR_STYLUS_DOWN, 250, y, 0.5f, 0, 0);
            for (int i = 1; i <= int(steps); ++i) {
                lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 250 + 300 * float(i) / steps, y + 10, 0.5f, 0, 0);
            }
            lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 550, y + 10, 0.5f, 0, 0);
        }
        lpr_canvas_stylus(f.canvas, LPR_STYLUS_DOWN, 400, 90, 0.5f, 1, 0);
        for (int i = 0; i <= 20; ++i) lpr_canvas_stylus(f.canvas, LPR_STYLUS_MOVE, 400, 90 + float(i) * 20, 0.5f, 1, 0);
        lpr_canvas_stylus(f.canvas, LPR_STYLUS_UP, 400, 500, 0.5f, 1, 0);
        lpr_canvas_undo(f.canvas);
        lpr_canvas_undo(f.canvas);
        lpr_canvas_redo(f.canvas);
        if (round % 4 == 3) CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
        lpr_canvas_scroll(f.canvas, 0, 150);
        if (round == 6) lpr_canvas_zoom_at(f.canvas, 1.5f, 400, 300);
    }
    done = true;
    compositor.join();
    CHECK_EQ(lpr_canvas_save(f.canvas, copy.c_str()), LPR_OK);
    int total = 0;
    for (int page = 0; page < 3; ++page) total += inkCount(f.core, copy, page);
    CHECK(total > 0);
    CHECK_EQ(lpr_canvas_edit_state(f.canvas) & LPR_EDIT_DIRTY, 0u);
    std::filesystem::remove(path);
    std::filesystem::remove(copy);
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

namespace {
Layout letterPages(int n, const LayoutOptions& o) {
    Layout l;
    l.set(std::vector<double>(size_t(n), 612), std::vector<double>(size_t(n), 792), o);
    return l;
}
}  // namespace

TEST_CASE("spreads: pairs meet at one spine, the cover alone, mirrored right to left") {
    LayoutOptions o;
    o.spreads = true;
    Layout l = letterPages(5, o);
    CHECK_EQ(l.spreadCount(), 3);  // [0] [1 2] [3 4]
    CHECK_EQ(l.spreadOf(0), 0);
    CHECK_EQ(l.spreadOf(2), 1);
    CHECK_EQ(l.spreadFirst(2), 3);
    const double spine = Layout::kGap + 612 + Layout::kSpineGap / 2;
    CHECK(near(l.width(), 2 * 612 + Layout::kSpineGap + 2 * Layout::kGap));
    CHECK(near(l.page(0).x, spine + Layout::kSpineGap / 2));  // the cover on the right, like a book
    CHECK(near(l.page(1).right(), spine - Layout::kSpineGap / 2));
    CHECK(near(l.page(2).x, spine + Layout::kSpineGap / 2));
    CHECK(near(l.page(1).y, l.page(2).y));
    CHECK(l.page(3).y > l.page(1).bottom());
    int a, b;
    l.pagesIn({0, l.page(1).y + 10, 100, 10}, &a, &b);  // whole spreads: both pages of the row
    CHECK_EQ(a, 1);
    CHECK_EQ(b, 2);

    o.rightToLeft = true;
    Layout r = letterPages(5, o);
    CHECK(r.page(0).right() < r.page(1).x + 1);  // cover on the left
    CHECK(r.page(1).x > r.page(2).x);            // the earlier page on the right
    o.coverAlone = false;
    Layout n = letterPages(5, o);
    CHECK_EQ(n.spreadCount(), 3);  // [0 1] [2 3] [4]
    CHECK_EQ(n.spreadLast(0), 1);
    CHECK(n.page(0).x > n.page(1).x);
}

TEST_CASE("horizontal flow: across from the left, or from the right reading right to left") {
    LayoutOptions o;
    o.horizontal = true;
    Layout l = letterPages(4, o);
    CHECK(near(l.height(), 792 + 2 * Layout::kGap));
    CHECK(l.page(1).x > l.page(0).right());
    int a, b;
    l.pagesIn({l.page(2).x + 1, 0, 10, 10}, &a, &b);
    CHECK_EQ(a, 2);
    CHECK_EQ(b, 2);
    Camera c;
    c.setLayout(&l);
    c.resize(1000, 800);
    CHECK(near(c.zoom(), 800 / l.height()));  // fit across the flow: the height
    CHECK_EQ(c.page(), 0);
    c.turn(+1);
    CHECK(c.x() > 0);  // a screen to the right

    o.rightToLeft = true;
    Layout r = letterPages(4, o);
    CHECK(r.page(0).x > r.page(3).x);
    r.pagesIn({r.page(1).x + 1, 0, r.page(0).right() - r.page(1).x, 10}, &a, &b);
    CHECK_EQ(a, 0);
    CHECK_EQ(b, 1);
    Camera d;
    d.setLayout(&r);
    d.resize(1000, 800);
    d.fitWidth();
    CHECK_EQ(d.page(), 0);  // starts at the right end
    CHECK(near(d.x() + 1000 / d.zoom(), r.width()));
    const double x0 = d.x();
    d.turn(+1);
    CHECK(d.x() < x0);  // forward goes left
    d.goToPage(2);
    CHECK_EQ(d.page(), 2);
}

TEST_CASE("paged spreads turn by pairs; right to left, the left zone and a swipe to the right go forward") {
    LayoutOptions o;
    o.spreads = true;
    o.rightToLeft = true;
    Layout l = letterPages(6, o);  // [0] [1 2] [3 4] [5]
    Camera c;
    c.setLayout(&l);
    c.setPaged(true);
    c.resize(1200, 800);
    CHECK_EQ(c.page(), 0);
    c.goToPage(2);
    CHECK_EQ(c.page(), 1);  // the spread's first page
    CHECK(near(c.zoom(), std::min(1200 / l.spread(1).w, 800 / l.spread(1).h)));
    double t = 1;
    auto tap = [&](double x) {
        c.touch({{1, x, 400}}, t, false);
        t += 0.1;
        c.touch({}, t, false);
        t += 1;
    };
    tap(50);  // left zone: forward when reading right to left
    CHECK_EQ(c.page(), 3);
    tap(1150);
    CHECK_EQ(c.page(), 1);
    c.touch({{1, 300, 400}}, t, false);  // a swipe to the right
    c.touch({{1, 500, 405}}, t + 0.05, false);
    c.touch({{1, 700, 410}}, t + 0.1, false);
    c.touch({}, t + 0.12, false);
    CHECK_EQ(c.page(), 3);
    c.turn(+1);
    CHECK_EQ(c.page(), 5);
    c.turn(+1);  // the last spread: stays
    CHECK_EQ(c.page(), 5);
}

TEST_CASE("changing the layout keeps the page being read") {
    const std::string path =
        writeTemp("lpr_canvas_layout.pdf", lpr::test::makePdf(12, "Layout", 612, 792, "0 g 72 72 200 200 re f"));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 1000, 800);
    int64_t t = 1'000'000'000;
    f.settle(t);
    lpr_canvas_go_to_page(f.canvas, 5);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 5);
    lpr_canvas_layout l;
    lpr_canvas_layout_init(&l);
    CHECK_EQ(l.cover_alone, 1);
    l.spreads = 1;
    lpr_canvas_set_layout(f.canvas, &l);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 5);  // [5 6] with the cover alone
    l.spreads = 0;
    l.horizontal = 1;
    l.right_to_left = 1;
    lpr_canvas_set_layout(f.canvas, &l);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 5);
    f.settle(t);
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    lpr_canvas_get_stats(f.canvas, &s);
    CHECK(s.tiles_cached > 0);
    CHECK_EQ(s.first_visible_page, 5);
    lpr_canvas_set_paged(f.canvas, 1);
    lpr_canvas_turn(f.canvas, 1);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 6);
    std::filesystem::remove(path);
}

TEST_CASE("a document reopened where it was left keeps that place when the layout it asks for applies") {
    const std::string path =
        writeTemp("lpr_canvas_relayout.pdf", lpr::test::makePdf(6, "Relayout", 612, 792, "0 g 72 72 200 200 re f"));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 1860, 2480);
    lpr_canvas_layout l;
    lpr_canvas_layout_init(&l);
    l.spreads = 1;
    l.cover_alone = 0;  // the reader's choice: pairs [0 1] [2 3]...
    lpr_canvas_set_layout(f.canvas, &l);
    int64_t t = 1'000'000'000;
    f.settle(t);
    // Reopened near the end of the second page, which shares its row with the first.
    lpr_canvas_go_to(f.canvas, 1, 0.95f);
    float y = 0;
    const int read = lpr_canvas_reading_point(f.canvas, &y);
    CHECK(y > 0.9f);
    // The file asks for the cover alone, right to left: the place stays, not the top of the document.
    l.cover_alone = 1;
    l.right_to_left = 1;
    lpr_canvas_set_layout(f.canvas, &l);
    float after = 0;
    CHECK_EQ(lpr_canvas_reading_point(f.canvas, &after), read);
    CHECK(std::abs(after - y) < 0.01f);
    // One page at a time: the same point of the same page.
    l.spreads = 0;
    lpr_canvas_set_layout(f.canvas, &l);
    CHECK_EQ(lpr_canvas_reading_point(f.canvas, &after), read);
    CHECK(std::abs(after - y) < 0.01f);
    std::filesystem::remove(path);
}

TEST_CASE("tiles kept through a change of look or an edit are drawn on their own page after a layout change") {
    // Six pages of six colours: a texture's centre tells its page.
    const uint32_t colours[6] = {0xFF0000, 0x00C000, 0x0000FF, 0xE0E000, 0xE000E0, 0x00E0E0};
    std::vector<lpr::test::FixturePage> pages;
    for (uint32_t c : colours) {
        char fill[96];
        std::snprintf(fill, sizeof fill, "%.3f %.3f %.3f rg 0 0 612 792 re f", ((c >> 16) & 0xFF) / 255.0,
                      ((c >> 8) & 0xFF) / 255.0, (c & 0xFF) / 255.0);
        pages.push_back({fill, {}});
    }
    const std::string path = writeTemp("lpr_canvas_kept_tiles.pdf", lpr::test::makePdfPages(pages));
    auto pageOf = [&](uint32_t px) {  // nearest of the six colours (a paper tint shifts them a little)
        int best = -1;
        double bestD = 1e9;
        for (int i = 0; i < 6; ++i) {
            double d = 0;
            for (int sh : {0, 8, 16}) {
                const double a = (px >> sh) & 0xFF, b = (colours[i] >> sh) & 0xFF;
                d += (a - b) * (a - b);
            }
            if (d < bestD) bestD = d, best = i;
        }
        return best;
    };
    for (int round = 0; round < 24; ++round) {
        Fixture f;
        if (round == 2 || round == 3) {  // e-paper: final frames only
            lpr_canvas_display d;
            lpr_canvas_display_init(&d);
            d.epaper = 1;
            lpr_canvas_set_display(f.canvas, &d);
        }
        CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
        lpr_canvas_resize(f.canvas, 1000, 1400);
        lpr_canvas_layout l;
        lpr_canvas_layout_init(&l);
        l.spreads = 1;
        l.cover_alone = 0;  // [0 1] [2 3] [4 5]
        lpr_canvas_set_layout(f.canvas, &l);
        int64_t t = 1'000'000'000;
        if (round >= 4) {
            // The layout the file asks for comes while the first tiles are still being drawn.
            lpr_canvas_draw(f.canvas, t);
        } else {
            f.settle(t);
        }
        if (round >= 3) {
            // Only the layout changes.
        } else if (round == 0 || round == 2) {
            // A change of look keeps the tiles shown until the new ones are complete...
            lpr_canvas_display d;
            lpr_canvas_display_init(&d);
            d.paper = 0xF4ECD8;
            d.epaper = round == 2;
            lpr_canvas_set_display(f.canvas, &d);
        } else {
            // ...and so does an edit, over its page.
            lpr_canvas_set_tool(f.canvas, LPR_TOOL_PEN, nullptr);
            stroke(f.canvas, 300, 300, 400, 320);
        }
        t += 16'666'667;
        lpr_canvas_draw(f.canvas, t);
        // ...when the layout changes: [0] [2 1] [4 3] [5].
        l.cover_alone = 1;
        l.right_to_left = 1;
        lpr_canvas_set_layout(f.canvas, &l);
        // Each frame until settled, then the final one: every texture drawn where its own page is in the final
        // frame (no tile of one page over another).
        std::vector<std::vector<Recorder::Drawn>> frames;
        std::map<uint32_t, uint32_t> centre;
        for (int i = 0; i < 200; ++i) {
            if (i > 0 || round < 4) waitIdle(f.canvas);  // the first time, the view learns of it mid-render
            t += 16'666'667;
            const unsigned r = lpr_canvas_draw(f.canvas, t);
            if (r & LPR_DRAW_PRESENT) {  // e-paper draws complete frames only
                frames.push_back(f.rec->drawn);
                for (const auto& d : f.rec->drawn) centre[d.texture] = f.rec->textures[d.texture].centre;
            }
            if (!(r & LPR_DRAW_AGAIN) && i > 3) break;
        }
        f.settle(t);
        t += 16'666'667;
        lpr_canvas_refresh(f.canvas, 0);
        lpr_canvas_draw(f.canvas, t);
        const auto final = f.rec->drawn;
        CHECK(!final.empty());
        auto finalPageAt = [&](int x, int y) {
            for (const auto& d : final)
                if (x >= d.x && x < d.x + d.w && y >= d.y && y < d.y + d.h)
                    return pageOf(f.rec->textures[d.texture].centre);
            return -1;
        };
        int wrong = 0;
        for (const auto& frame : frames) {
            for (const auto& d : frame) {
                const int at = finalPageAt(d.x + d.w / 2, d.y + d.h / 2);
                if (at >= 0 && at != pageOf(centre[d.texture])) ++wrong;
            }
        }
        CHECK_EQ(wrong, 0);
    }
    std::filesystem::remove(path);
}

TEST_CASE("the reading point and the fingerprint bring a document back where it was left") {
    const std::string path =
        writeTemp("lpr_canvas_resume.pdf", lpr::test::makePdf(12, "Resume", 612, 792, "0 g 72 72 200 200 re f"));
    Fixture f;
    char id[65] = "x";
    CHECK_EQ(lpr_canvas_fingerprint(f.canvas, id), 0);
    CHECK_EQ(std::string(id), std::string());
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 1000, 800);
    CHECK_EQ(lpr_canvas_fingerprint(f.canvas, id), 1);
    lpr_document_summary summary;
    lpr_document_summary_init(&summary);
    CHECK_EQ(lpr_summarize_file(f.core, path.c_str(), nullptr, &summary), LPR_OK);
    CHECK_EQ(std::string(id), std::string(summary.fingerprint));

    float y = -1;
    CHECK_EQ(lpr_canvas_reading_point(f.canvas, &y), 0);
    CHECK(std::abs(y) < 0.01f);
    lpr_canvas_go_to(f.canvas, 7, 0.4f);
    CHECK_EQ(lpr_canvas_reading_point(f.canvas, &y), 7);
    CHECK(std::abs(y - 0.4f) < 0.01f);
    CHECK_EQ(lpr_canvas_reading_point(f.canvas, nullptr), 7);

    // Coming back: a new canvas on the same file, sent to the saved point.
    Fixture g;
    CHECK_EQ(lpr_canvas_open_file(g.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(g.canvas, 1000, 800);
    lpr_canvas_go_to(g.canvas, 7, y);
    float back = 0;
    CHECK_EQ(lpr_canvas_reading_point(g.canvas, &back), 7);
    CHECK(std::abs(back - y) < 0.01f);

    // The shell may send it before the view has a size.
    Fixture h;
    CHECK_EQ(lpr_canvas_open_file(h.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_go_to(h.canvas, 7, y);
    lpr_canvas_resize(h.canvas, 1000, 800);
    CHECK_EQ(lpr_canvas_reading_point(h.canvas, &back), 7);
    CHECK(std::abs(back - y) < 0.01f);

    lpr_canvas_set_paged(f.canvas, 1);  // paged: the whole page
    CHECK_EQ(lpr_canvas_reading_point(f.canvas, &y), 7);
    CHECK_EQ(y, 0.0f);
}

TEST_CASE("a cache folder keeps page images between runs") {
    const std::string path =
        writeTemp("lpr_canvas_disk.pdf", lpr::test::makePdf(6, "Disk", 612, 792, "0 g 72 72 200 200 re f"));
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "lpr_canvas_disk_cache";
    std::filesystem::remove_all(dir);
    {
        Fixture f(0, dir.string().c_str());
        CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
        lpr_canvas_resize(f.canvas, 800, 1000);
        int64_t t = 1'000'000'000;
        f.settle(t);
        CHECK(lpr_core_cache_usage(f.core) > 0);  // previews and the screen's tiles
    }
    {
        Fixture g(0, dir.string().c_str());
        CHECK(lpr_core_cache_usage(g.core) > 0);  // still there for the next run
        lpr_core_clear_cache(g.core);
        CHECK_EQ(lpr_core_cache_usage(g.core), uint64_t(0));
    }
    Fixture none;
    CHECK_EQ(lpr_core_cache_usage(none.core), uint64_t(0));
    lpr_core_clear_cache(none.core);
    std::filesystem::remove_all(dir);
    std::filesystem::remove(path);
}

TEST_CASE("wheel scrolling and pointer zoom") {
    const std::string path =
        writeTemp("lpr_canvas_scroll.pdf", lpr::test::makePdf(12, "Scroll", 612, 792, "0 g 72 72 200 200 re f"));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 1000, 800);
    int64_t t = 1'000'000'000;
    f.settle(t);
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    lpr_canvas_get_stats(f.canvas, &s);
    const float fit = s.zoom;
    // Pages are 1000 px wide, so 1294 px tall plus the gap: three pages and a half down.
    lpr_canvas_scroll(f.canvas, 0, 3.5f * 1294);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 3);
    lpr_canvas_scroll(f.canvas, 0, -1e7f);  // stops at the top
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 0);
    lpr_canvas_scroll(f.canvas, 0, NAN);  // ignored
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 0);
    // Zoom around the bottom right corner: that point of the page stays under the pointer.
    lpr_canvas_zoom_at(f.canvas, 2, 1000, 800);
    f.settle(t);
    lpr_canvas_get_stats(f.canvas, &s);
    CHECK(std::fabs(s.zoom - 2 * fit) < 0.01f * fit);
    lpr_canvas_scroll(f.canvas, 1e7f, 0);  // stops at the right edge: 1000 px of the 2000 px wide page
    lpr_canvas_zoom_at(f.canvas, 0.5f, 1000, 800);
    f.settle(t);
    lpr_canvas_get_stats(f.canvas, &s);
    CHECK(std::fabs(s.zoom - fit) < 0.01f * fit);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 0);
    std::filesystem::remove(path);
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

namespace {

std::string textLine(const std::string& text, double y) {
    return "BT /F1 24 Tf 72 " + std::to_string(y) + " Td (" + text + ") Tj ET\n";
}

lpr_search_state searchUntilDone(lpr_canvas* canvas) {
    lpr_search_state s;
    lpr_search_state_init(&s);
    for (int i = 0; i < 500; ++i) {
        lpr_canvas_search_state(canvas, &s);
        if (s.done) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return s;
}

void tap(lpr_canvas* canvas, float x, float y, int64_t& t) {
    const int32_t id = 1;
    const float xy[2] = {x, y};
    lpr_canvas_touch(canvas, 1, &id, xy, t, 0);
    t += 50'000'000;
    lpr_canvas_touch(canvas, 0, nullptr, nullptr, t, 0);
    t += 16'666'667;
}

}  // namespace

TEST_CASE("search finds text on every page, highlights it and steps through it") {
    std::vector<lpr::test::FixturePage> pages(6);
    for (auto& p : pages) p.content = textLine("plain hay", 700);
    pages[1].content += textLine("a needle here", 400);
    pages[4].content += textLine("needle and Needle", 400);
    const std::string path = writeTemp("lpr_canvas_search.pdf", lpr::test::makePdfPages(pages));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);
    CHECK_EQ(lpr_canvas_search(f.canvas, "needle", nullptr), LPR_OK);
    lpr_search_state s = searchUntilDone(f.canvas);
    CHECK_EQ(s.done, 1);
    CHECK_EQ(s.active, 1);
    CHECK_EQ(s.count, 3);  // case is ignored by default
    CHECK_EQ(s.pages_searched, 6);
    CHECK_EQ(s.current, -1);
    lpr_search_match m;
    lpr_search_match_init(&m);
    CHECK_EQ(lpr_canvas_search_get(f.canvas, 0, &m), LPR_OK);
    CHECK_EQ(m.page, 1);
    CHECK_EQ(std::string(m.snippet).substr(size_t(m.match_offset), size_t(m.match_length)), std::string("needle"));
    CHECK_EQ(lpr_canvas_search_get(f.canvas, 3, &m), LPR_ERR_ARGUMENT);
    // From page 2, the next match is on page 4; then the next one, then round to the first.
    lpr_canvas_go_to_page(f.canvas, 2);
    CHECK_EQ(lpr_canvas_search_step(f.canvas, 1), 1);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 4);
    CHECK_EQ(lpr_canvas_search_step(f.canvas, 1), 2);
    CHECK_EQ(lpr_canvas_search_step(f.canvas, 1), 0);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 1);
    CHECK_EQ(lpr_canvas_search_step(f.canvas, -1), 2);
    // The matches on screen are drawn over the page, the current one in its own colour.
    f.rec->blends = 0;
    f.settle(t);
    t += 16'666'667;
    lpr_canvas_refresh(f.canvas, 0);
    lpr_canvas_draw(f.canvas, t);
    CHECK(f.rec->blends >= 1);
    // Started from page 3, the matches come from there on, then round from the first page.
    lpr_canvas_search_clear(f.canvas);
    lpr_canvas_go_to_page(f.canvas, 3);
    CHECK_EQ(lpr_canvas_search(f.canvas, "needle", nullptr), LPR_OK);
    s = searchUntilDone(f.canvas);
    CHECK_EQ(s.count, 3);
    CHECK_EQ(lpr_canvas_search_get(f.canvas, 0, &m), LPR_OK);
    CHECK_EQ(m.page, 4);
    CHECK_EQ(lpr_canvas_search_get(f.canvas, 2, &m), LPR_OK);
    CHECK_EQ(m.page, 1);
    CHECK_EQ(lpr_canvas_search_step(f.canvas, 1), 0);  // the first from the page being read
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 4);
    // Case matters when asked.
    lpr_search_options o;
    lpr_search_options_init(&o);
    o.match_case = 1;
    CHECK_EQ(lpr_canvas_search(f.canvas, "Needle", &o), LPR_OK);
    s = searchUntilDone(f.canvas);
    CHECK_EQ(s.count, 1);
    lpr_canvas_search_clear(f.canvas);
    lpr_canvas_search_state(f.canvas, &s);
    CHECK_EQ(s.active, 0);
    CHECK_EQ(s.count, 0);
    f.rec->blends = 0;
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK_EQ(f.rec->blends, 0);
    // A search running when the document closes stops first.
    CHECK_EQ(lpr_canvas_search(f.canvas, "hay", nullptr), LPR_OK);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_search_state(f.canvas, &s);
    CHECK_EQ(s.active, 0);
    std::filesystem::remove(path);
}

TEST_CASE("a tap on a link goes to its page, and a web link asks the shell") {
    std::vector<lpr::test::FixturePage> pages(5);
    for (auto& p : pages) p.content = textLine("page", 700);
    pages[0].annots = {
        "<< /Type /Annot /Subtype /Link /Rect [72 692 540 772] /A << /S /URI /URI (https://example.org/a) >> >>",
        "<< /Type /Annot /Subtype /Link /Rect [72 300 540 500] /Dest [{P3} /XYZ 0 396 0] >>",
    };
    const std::string path = writeTemp("lpr_canvas_links.pdf", lpr::test::makePdfPages(pages));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);  // page 0 drawn: its links are known
    // At fit width the zoom is 800 / (612 + 2 gaps); the page starts one gap down.
    const double z = 800.0 / (612 + 2 * Layout::kGap);
    auto sy = [&](double pdfY) { return float((Layout::kGap + (792 - pdfY)) * z); };
    tap(f.canvas, 400, sy(730), t);
    CHECK(!f.events.empty());
    CHECK_EQ(f.events.back().first, int(LPR_EVENT_LINK));
    char buf[64];
    CHECK_EQ(lpr_canvas_take_link(f.canvas, nullptr, 0), size_t(21));  // measured, kept
    CHECK_EQ(lpr_canvas_take_link(f.canvas, buf, sizeof buf), size_t(21));
    CHECK_EQ(std::string(buf), std::string("https://example.org/a"));
    CHECK_EQ(lpr_canvas_take_link(f.canvas, buf, sizeof buf), size_t(0));  // taken
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 0);
    // An internal link: page 3, half way down.
    tap(f.canvas, 400, sy(400), t);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 3);
    CHECK_EQ(f.events.back().first, int(LPR_EVENT_PAGE));
    CHECK_EQ(f.events.back().second, 3);
    // A tap away from links does nothing of the kind.
    const size_t before = f.events.size();
    f.settle(t);
    tap(f.canvas, 400, 300, t);
    CHECK_EQ(f.events.size(), before);
    std::filesystem::remove(path);
}

namespace {

std::string selectedText(lpr_canvas* canvas) {
    char buf[256];
    lpr_canvas_selection_text(canvas, buf, sizeof buf);
    return buf;
}

void touchAt(lpr_canvas* canvas, float x, float y, int64_t t) {
    const int32_t id = 1;
    const float xy[2] = {x, y};
    lpr_canvas_touch(canvas, 1, &id, xy, t, 0);
}

}  // namespace

TEST_CASE("a long press selects a word, dragging extends it, handles move its ends, a tap clears it") {
    std::vector<lpr::test::FixturePage> pages(3);
    for (auto& p : pages) p.content = textLine("hello brave new world", 700) + textLine("second line", 674);
    const std::string path = writeTemp("lpr_canvas_select.pdf", lpr::test::makePdfPages(pages));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);  // page 0 loaded: its text is at hand
    const double z = 800.0 / (612 + 2 * Layout::kGap);
    auto sx = [&](double px) { return float((Layout::kGap + px) * z); };
    auto sy = [&](double py) { return float((Layout::kGap + (792 - py)) * z); };
    // One line of Helvetica 24 at y 700: the press at x 150 lands on "brave", x 270 on "world".
    CHECK_EQ(lpr_canvas_select_at(f.canvas, sx(400), sy(400)), 0);  // no text there
    touchAt(f.canvas, sx(150), sy(706), t);
    CHECK_EQ(lpr_canvas_select_at(f.canvas, sx(150), sy(706)), 1);
    CHECK_EQ(f.events.back().first, int(LPR_EVENT_SELECTION));
    CHECK_EQ(selectedText(f.canvas), std::string("brave"));
    lpr_selection s;
    lpr_selection_init(&s);
    lpr_canvas_selection(f.canvas, &s);
    CHECK_EQ(s.active, 1);
    CHECK_EQ(s.page, 0);
    CHECK_EQ(s.dragging, 1);
    // The finger still down extends the selection, and the page does not move.
    lpr_canvas_stats st;
    lpr_canvas_stats_init(&st);
    t += 16'666'667;
    touchAt(f.canvas, sx(270), sy(706), t);
    CHECK(selectedText(f.canvas).rfind("brave new w", 0) == 0);
    t += 16'666'667;
    lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t, 0);
    lpr_canvas_selection(f.canvas, &s);
    CHECK_EQ(s.active, 1);
    CHECK_EQ(s.dragging, 0);
    CHECK(s.x0 > sx(100) && s.x0 < sx(150));  // starts at "brave", left of the press
    // The start handle, below the start of the selection, drags the start back into "hello".
    t += 500'000'000;
    touchAt(f.canvas, s.x0, s.y1 + 8, t);
    lpr_canvas_selection(f.canvas, &s);
    CHECK_EQ(s.dragging, 1);
    t += 16'666'667;
    touchAt(f.canvas, sx(100), sy(706), t);
    t += 16'666'667;
    lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t, 0);
    CHECK(selectedText(f.canvas).find("lo brave new w") != std::string::npos);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 0);
    // The end handle, held by its knob below the line and moved along it, stays on that line.
    lpr_canvas_selection(f.canvas, &s);
    const float knobY = s.y1 + 8;
    t += 500'000'000;
    touchAt(f.canvas, s.x1, knobY, t);
    t += 16'666'667;
    touchAt(f.canvas, sx(500), knobY, t);  // past the end of the line
    t += 16'666'667;
    lpr_canvas_touch(f.canvas, 0, nullptr, nullptr, t, 0);
    {
        const std::string text = selectedText(f.canvas);
        CHECK(text.size() >= 5 && text.compare(text.size() - 5, 5, "world") == 0);
        CHECK(text.find("second") == std::string::npos);
    }
    // A tap away from the handles clears it, and does nothing else.
    t += 500'000'000;
    tap(f.canvas, 400, 300, t);
    lpr_canvas_selection(f.canvas, &s);
    CHECK_EQ(s.active, 0);
    CHECK_EQ(f.events.back().first, int(LPR_EVENT_SELECTION));
    CHECK_EQ(f.events.back().second, 0);
    CHECK_EQ(selectedText(f.canvas), std::string());
    // Selected with no finger down, it is not being dragged; it is drawn over its page and goes with the
    // document.
    CHECK_EQ(lpr_canvas_select_at(f.canvas, sx(150), sy(706)), 1);
    lpr_canvas_selection(f.canvas, &s);
    CHECK_EQ(s.dragging, 0);
    CHECK_EQ(selectedText(f.canvas), std::string("brave"));
    f.rec->blends = 0;
    lpr_canvas_refresh(f.canvas, 0);
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK(f.rec->blends >= 1);
    CHECK_EQ(f.rec->lastBlend, 0x471D5BD6u);
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_selection(f.canvas, &s);
    CHECK_EQ(s.active, 0);
    std::filesystem::remove(path);
}

TEST_CASE("layers: listed as the document orders them, and turning one on draws the pages again") {
    std::vector<lpr::test::FixturePage> pages(2);
    for (auto& p : pages)
        p.content = "/OC /W BDC 0 0 1 rg 100 600 100 100 re f EMC /OC /N BDC 1 0 0 rg 0 0 612 792 re f EMC";
    lpr::test::FixtureExtras extras;
    extras.objects = {"<< /Type /OCG /Name (Walls) >>", "<< /Type /OCG /Name <FEFF004E006F007400650073002000E9> >>"};
    extras.catalog = "/OCProperties << /OCGs [{X0} {X1}] /D << /Order [{X0} {X1}] /OFF [{X1}] >> >>";
    extras.resources = "/Properties << /W {X0} /N {X1} >>";
    const std::string path = writeTemp("lpr_canvas_layers.pdf", lpr::test::makePdfPages(pages, 612, 792, extras));
    Fixture f;
    CHECK_EQ(lpr_canvas_layer_rows(f.canvas), 0);  // nothing open
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    int64_t t = 1'000'000'000;
    f.settle(t);
    CHECK_EQ(lpr_canvas_layer_rows(f.canvas), 2);
    lpr_layer_row row;
    lpr_layer_row_init(&row);
    CHECK_EQ(lpr_canvas_layer_row(f.canvas, 0, &row), 1);
    CHECK_EQ(std::string(row.name), std::string("Walls"));
    CHECK_EQ(row.visible, 1);
    CHECK_EQ(lpr_canvas_layer_row(f.canvas, 1, &row), 1);
    CHECK_EQ(std::string(row.name), std::string("Notes \xC3\xA9"));
    CHECK_EQ(row.visible, 0);
    CHECK_EQ(row.depth, 0);
    CHECK_EQ(lpr_canvas_layer_row(f.canvas, 2, &row), 0);
    // The full-page red layer is off: every tile is white in the middle.
    auto redTiles = [&] {
        int red = 0;
        for (const auto& [id, tex] : f.rec->textures)
            if ((tex.centre & 0x00FFFFFFu) != 0x00FFFFFFu) ++red;
        return red;
    };
    CHECK_EQ(redTiles(), 0);
    const size_t tiles = f.rec->textures.size();
    lpr_canvas_set_layer_visible(f.canvas, row.layer, 1);
    f.settle(t);
    CHECK(redTiles() > 0);
    CHECK_EQ(f.rec->textures.size(), tiles);  // replaced, not added
    lpr_canvas_layer_row(f.canvas, 1, &row);
    CHECK_EQ(row.visible, 1);
    lpr_canvas_reset_layers(f.canvas);
    f.settle(t);
    CHECK_EQ(redTiles(), 0);
    std::filesystem::remove(path);
}

namespace {

lpr_comments_state commentsUntilDone(lpr_canvas* canvas) {
    lpr_comments_state s;
    lpr_comments_state_init(&s);
    for (int i = 0; i < 500; ++i) {
        lpr_canvas_comments_state(canvas, &s);
        if (s.done) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return s;
}

std::string commentText(lpr_canvas* canvas, int index, int reply) {
    char buf[256];
    lpr_canvas_comment_text(canvas, index, reply, buf, sizeof buf);
    return buf;
}

}  // namespace

TEST_CASE("comments: listed with their replies and state, shown on their page, and a tap on a note reads it") {
    // Page 0 objects: 4 page, 5 content, then annotations 6, 7, 8, 9, 10, 11.
    std::vector<lpr::test::FixturePage> pages(2);
    pages[0].annots = {
        "<< /Type /Annot /Subtype /Text /Rect [100 600 124 624] /Contents (Check this figure) /T (Ana) "
        "/M (D:20240131120000+01'00') /C [1 0.8 0] /Popup 11 0 R >>",
        "<< /Type /Annot /Subtype /Text /Rect [100 600 124 624] /Contents (Fixed in the next draft) /T (Luis) "
        "/IRT 6 0 R /M (D:20240201093000Z) >>",
        "<< /Type /Annot /Subtype /Text /Rect [100 600 124 624] /T (Ana) /IRT 6 0 R /State (Completed) "
        "/StateModel (Review) >>",
        "<< /Type /Annot /Subtype /Highlight /Rect [72 400 300 424] /QuadPoints [72 424 300 424 72 400 300 400] "
        "/T (Ana) >>",
        "<< /Type /Annot /Subtype /Link /Rect [72 200 300 224] /A << /S /URI /URI (https://example.com) >> >>",
        "<< /Type /Annot /Subtype /Popup /Rect [130 500 330 600] /Parent 6 0 R >>",
    };
    pages[1].annots = {
        "<< /Type /Annot /Subtype /FreeText /Rect [72 700 300 730] /Contents (Draft) /DA (/F1 12 Tf) >>"};
    const std::string path = writeTemp("lpr_canvas_comments.pdf", lpr::test::makePdfPages(pages));
    Fixture f;
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_canvas_resize(f.canvas, 800, 600);
    lpr_canvas_comments_load(f.canvas);
    const lpr_comments_state st = commentsUntilDone(f.canvas);
    CHECK_EQ(st.done, 1);
    CHECK_EQ(st.count, 3);  // the note, the highlight, the free text; not the replies, the link or the popup
    CHECK_EQ(st.pages_scanned, 2);
    lpr_comment c;
    lpr_comment_init(&c);
    CHECK_EQ(lpr_canvas_comment(f.canvas, 0, &c), 1);
    CHECK_EQ(std::string(c.type), std::string("Text"));
    CHECK_EQ(std::string(c.author), std::string("Ana"));
    CHECK_EQ(std::string(c.date), std::string("2024-01-31 12:00"));
    CHECK_EQ(std::string(c.state), std::string("Completed"));
    CHECK_EQ(c.has_color, 1);
    CHECK_EQ(c.color, 0xFFCC00u);
    CHECK_EQ(c.replies, 1);  // the state change without text is not a reply
    CHECK_EQ(commentText(f.canvas, 0, -1), std::string("Check this figure"));
    CHECK_EQ(commentText(f.canvas, 0, 0), std::string("Fixed in the next draft"));
    lpr_comment_reply r;
    lpr_comment_reply_init(&r);
    CHECK_EQ(lpr_canvas_comment_reply(f.canvas, 0, 0, &r), 1);
    CHECK_EQ(std::string(r.author), std::string("Luis"));
    CHECK_EQ(lpr_canvas_comment_reply(f.canvas, 0, 1, &r), 0);
    CHECK_EQ(lpr_canvas_comment(f.canvas, 1, &c), 1);
    CHECK_EQ(std::string(c.type), std::string("Highlight"));
    CHECK_EQ(lpr_canvas_comment(f.canvas, 2, &c), 1);
    CHECK_EQ(c.page, 1);
    CHECK_EQ(lpr_canvas_comment(f.canvas, 3, &c), 0);
    // Shown: the view goes to its page and it is marked there.
    int64_t t = 1'000'000'000;
    lpr_canvas_comment_show(f.canvas, 2);
    f.settle(t);
    CHECK_EQ(lpr_canvas_current_page(f.canvas), 1);
    f.rec->blends = 0;
    lpr_canvas_refresh(f.canvas, 0);
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK_EQ(f.rec->lastBlend, 0x2E1D5BD6u);
    lpr_canvas_comment_unmark(f.canvas);
    f.rec->blends = 0;
    t += 16'666'667;
    lpr_canvas_draw(f.canvas, t);
    CHECK_EQ(f.rec->blends, 0);
    // A tap on the note on page 0 reads it as the tapped comment.
    lpr_canvas_go_to_page(f.canvas, 0);
    f.settle(t);
    const double z = 800.0 / (612 + 2 * Layout::kGap);
    const float nx = float((Layout::kGap + 112) * z), ny = float((Layout::kGap + (792 - 612)) * z);
    f.events.clear();
    t += 500'000'000;
    tap(f.canvas, nx, ny, t);
    t += 500'000'000;
    lpr_canvas_draw(f.canvas, t);
    bool sawComment = false;
    for (const auto& e : f.events) sawComment |= e.first == int(LPR_EVENT_COMMENT);
    CHECK(sawComment);
    CHECK_EQ(lpr_canvas_comment(f.canvas, LPR_COMMENT_TAPPED, &c), 1);
    CHECK_EQ(std::string(c.author), std::string("Ana"));
    CHECK_EQ(commentText(f.canvas, LPR_COMMENT_TAPPED, -1), std::string("Check this figure"));
    // Opening a document forgets them, until they are asked for again.
    CHECK_EQ(lpr_canvas_open_file(f.canvas, path.c_str(), nullptr), LPR_OK);
    lpr_comments_state again;
    lpr_comments_state_init(&again);
    lpr_canvas_comments_state(f.canvas, &again);
    CHECK_EQ(again.active, 0);
    CHECK_EQ(again.count, 0);
    CHECK_EQ(lpr_canvas_comment(f.canvas, LPR_COMMENT_TAPPED, &c), 0);
    std::filesystem::remove(path);
}
