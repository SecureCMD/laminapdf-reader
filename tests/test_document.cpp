// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <laminapdf/laminapdf.h>
#include <laminapdf_reader/reader.h>

#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "pdf_fixture.h"

using lpr::test::FixtureExtras;
using lpr::test::FixturePage;
using lpr::test::makePdf;
using lpr::test::makePdfPages;

namespace {

struct Core {
    lpr_core* core = nullptr;
    Core() { lpr_core_create(&core); }
    ~Core() { lpr_core_destroy(core); }
};

lpr_document_summary summarize(lpr_core* core, const std::string& bytes, lpr_status* status) {
    lpr_document_summary s;
    lpr_document_summary_init(&s);
    *status = lpr_summarize_memory(core, bytes.data(), bytes.size(), nullptr, &s);
    return s;
}

bool isHex64(const char* s) {
    if (std::strlen(s) != 64) return false;
    for (const char* p = s; *p; ++p)
        if (!std::isxdigit(static_cast<unsigned char>(*p))) return false;
    return true;
}

}  // namespace

TEST_CASE("versions") {
    CHECK(std::strlen(lpr_version_string()) > 0);
    // The engine linked in is the one whose header the core was built against.
    CHECK_EQ(std::string(lpr_engine_version_string()), std::string(LAMINAPDF_VERSION_STRING));
}

TEST_CASE("summary of a valid file") {
    Core c;
    CHECK(c.core != nullptr);
    lpr_status st;
    lpr_document_summary s = summarize(c.core, makePdf(3), &st);
    CHECK_EQ(st, LPR_OK);
    CHECK_EQ(s.page_count, 3);
    CHECK_EQ(s.encrypted, 0);
    CHECK_EQ(s.repaired, 0);
    CHECK(isHex64(s.fingerprint));
}

TEST_CASE("fingerprint follows the bytes") {
    Core c;
    lpr_status st;
    const std::string a = makePdf(2, "Alpha");
    lpr_document_summary s1 = summarize(c.core, a, &st);
    lpr_document_summary s2 = summarize(c.core, a, &st);
    lpr_document_summary s3 = summarize(c.core, makePdf(2, "Bravo"), &st);
    CHECK_EQ(std::string(s1.fingerprint), std::string(s2.fingerprint));
    CHECK(std::string(s1.fingerprint) != std::string(s3.fingerprint));
}

TEST_CASE("damaged cross-reference is repaired") {
    Core c;
    std::string bytes = makePdf(4);
    bytes.replace(bytes.rfind("startxref\n") + 10, 1, "9");  // point startxref at the wrong offset
    lpr_status st;
    lpr_document_summary s = summarize(c.core, bytes, &st);
    CHECK_EQ(st, LPR_OK);
    CHECK_EQ(s.repaired, 1);
    CHECK_EQ(s.page_count, 4);
}

TEST_CASE("errors") {
    Core c;
    lpr_status st;
    summarize(c.core, "this is not a PDF file", &st);
    CHECK_EQ(st, LPR_ERR_FORMAT);

    lpr_document_summary s;
    lpr_document_summary_init(&s);
    CHECK_EQ(lpr_summarize_file(c.core, "/nonexistent/dir/file.pdf", nullptr, &s), LPR_ERR_IO);
    CHECK_EQ(lpr_summarize_file(nullptr, "x.pdf", nullptr, &s), LPR_ERR_ARGUMENT);
    s.size = 4;
    CHECK_EQ(lpr_summarize_memory(c.core, "x", 1, nullptr, &s), LPR_ERR_ARGUMENT);
    CHECK_EQ(lpr_core_create(nullptr), LPR_ERR_ARGUMENT);
    lpr_core_destroy(nullptr);
}

TEST_CASE("summary of a file on disk") {
    Core c;
    const auto path = std::filesystem::temp_directory_path() / "lpr_test_summary.pdf";
    const std::string bytes = makePdf(5);
    {
        std::ofstream f(path, std::ios::binary);
        CHECK(f.good());
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    lpr_document_summary s;
    lpr_document_summary_init(&s);
    CHECK_EQ(lpr_summarize_file(c.core, path.string().c_str(), nullptr, &s), LPR_OK);
    CHECK_EQ(s.page_count, 5);
    std::filesystem::remove(path);
}

TEST_CASE("a picture the file stores for its first page is used when it is large enough") {
    Core c;
    const auto path = std::filesystem::temp_directory_path() / "lpr_test_thumb_stored.pdf";
    // The page is white; the stored picture (120 x 155) is black, so the result tells which one was used.
    FixtureExtras extras;
    extras.page = "/Thumb {X0}";
    extras.objects.push_back("<< /Width 120 /Height 155 /ColorSpace /DeviceGray /BitsPerComponent 8 /Length " +
                             std::to_string(120 * 155) + " >>\nstream\n" + std::string(120 * 155, '\0') +
                             "\nendstream");
    const std::string bytes = makePdfPages({FixturePage{}}, 612, 792, extras);
    {
        std::ofstream f(path, std::ios::binary);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    lpr_thumbnail* t = nullptr;
    CHECK_EQ(lpr_thumbnail_file(c.core, path.string().c_str(), nullptr, 150, &t), LPR_OK);
    CHECK_EQ(lpr_thumbnail_height(t), 194);  // the stored picture's shape: 150 * 155 / 120
    const auto* px = static_cast<const unsigned char*>(lpr_thumbnail_pixels(t));
    CHECK(px[(97 * 150 + 75) * 4] < 15);  // black: the stored picture
    lpr_thumbnail_close(t);
    t = nullptr;
    CHECK_EQ(lpr_thumbnail_file(c.core, path.string().c_str(), nullptr, 400, &t), LPR_OK);  // too small for this
    px = static_cast<const unsigned char*>(lpr_thumbnail_pixels(t));
    CHECK(px[(200 * 400 + 200) * 4] > 240);  // white: the page drawn
    lpr_thumbnail_close(t);
    std::filesystem::remove(path);
}

TEST_CASE("text in a font the file does not carry is drawn with the substitute fonts") {
    const auto path = std::filesystem::temp_directory_path() / "lpr_test_substitute.pdf";
    // Big black letters in Helvetica, which the file names but does not embed.
    const std::string bytes = makePdfPages({FixturePage{"0 g BT /F1 300 Tf 40 300 Td (WW) Tj ET", {}}});
    {
        std::ofstream f(path, std::ios::binary);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    auto inked = [&](const char* fontDir) {
        lpr_core_options o;
        lpr_core_options_init(&o);
        o.font_dir = fontDir;
        lpr_core* core = nullptr;
        if (lpr_core_create_with(&o, &core) != LPR_OK) return -1;
        struct Done {
            lpr_core* c;
            ~Done() { lpr_core_destroy(c); }
        } done{core};
        lpr_thumbnail* t = nullptr;
        if (lpr_thumbnail_file(core, path.string().c_str(), nullptr, 200, &t) != LPR_OK) return -1;
        const auto* px = static_cast<const unsigned char*>(lpr_thumbnail_pixels(t));
        int dark = 0;
        for (int i = 0, n = lpr_thumbnail_width(t) * lpr_thumbnail_height(t); i < n; ++i) dark += px[i * 4] < 100;
        lpr_thumbnail_close(t);
        return dark;
    };
    CHECK(inked(LPR_TEST_FONT_DIR) > 1000);
    CHECK_EQ(inked(nullptr), 0);  // what the apps showed before they shipped the fonts
    std::filesystem::remove(path);
}

TEST_CASE("thumbnail of the first page") {
    Core c;
    const auto path = std::filesystem::temp_directory_path() / "lpr_test_thumbnail.pdf";
    // A black square in the lower left quarter of a letter page (PDF y grows upwards).
    const std::string bytes = makePdf(3, "Thumb", 612, 792, "0 g 0 0 306 396 re f");
    {
        std::ofstream f(path, std::ios::binary);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    lpr_thumbnail* t = nullptr;
    CHECK_EQ(lpr_thumbnail_file(c.core, path.string().c_str(), nullptr, 160, &t), LPR_OK);
    CHECK(t != nullptr);
    CHECK_EQ(lpr_thumbnail_width(t), 160);
    CHECK_EQ(lpr_thumbnail_height(t), 207);  // 160 * 792 / 612
    const auto* px = static_cast<const unsigned char*>(lpr_thumbnail_pixels(t));
    auto at = [&](int x, int y) { return px + (size_t(y) * 160 + size_t(x)) * 4; };
    CHECK(at(20, 20)[0] > 240);    // top left: white paper
    CHECK(at(20, 190)[0] < 15);    // bottom left: the black square
    CHECK(at(150, 190)[0] > 240);  // bottom right: white
    CHECK_EQ(at(20, 190)[3], 255);
    lpr_thumbnail_close(t);
    lpr_thumbnail* none = nullptr;
    CHECK_EQ(lpr_thumbnail_file(c.core, path.string().c_str(), nullptr, 0, &none), LPR_ERR_ARGUMENT);
    CHECK(none == nullptr);
    std::filesystem::remove(path);
}
