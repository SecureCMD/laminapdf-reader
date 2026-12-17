// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Synthetic PDF files for the tests.
#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace lpr::test {

// A synthetic PDF with a correct cross-reference table. Each page is width x height points (the first one
// firstWidth wide when that is given); when 'content' is not empty every page draws it.
inline std::string makePdf(int pages, const std::string& title = "Test", double width = 612, double height = 792,
                           const std::string& content = "", double firstWidth = 0) {
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    std::string kids;
    for (int i = 0; i < pages; ++i) kids += std::to_string(4 + i) + " 0 R ";
    objs.push_back("<< /Type /Pages /Count " + std::to_string(pages) + " /Kids [" + kids + "] >>");
    objs.push_back("<< /Title (" + title + ") >>");
    auto box = [&](double w) { return "/MediaBox [0 0 " + std::to_string(w) + " " + std::to_string(height) + "]"; };
    const int contentObj = 4 + pages;
    for (int i = 0; i < pages; ++i)
        objs.push_back("<< /Type /Page /Parent 2 0 R " + box(i == 0 && firstWidth > 0 ? firstWidth : width) +
                       (content.empty() ? std::string() : " /Contents " + std::to_string(contentObj) + " 0 R") + " >>");
    if (!content.empty())
        objs.push_back("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "\nendstream");

    std::string out = "%PDF-1.7\n";
    std::vector<size_t> offsets;
    for (size_t i = 0; i < objs.size(); ++i) {
        offsets.push_back(out.size());
        out += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
    }
    const size_t xref = out.size();
    out += "xref\n0 " + std::to_string(objs.size() + 1) + "\n0000000000 65535 f \n";
    for (size_t off : offsets) {
        char line[24];
        std::snprintf(line, sizeof line, "%010zu 00000 n \n", off);
        out += line;
    }
    out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R /Info 3 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
    return out;
}

}  // namespace lpr::test
