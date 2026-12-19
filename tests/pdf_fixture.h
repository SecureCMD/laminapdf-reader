// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Synthetic PDF files for the tests.
#pragma once

#include <cmath>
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

// One outline item, in pre-order. top is the destination's top in page units (NaN: the whole page); a
// non-empty name makes the item use a named destination instead of an explicit one.
struct OutlineSpec {
    std::string title;
    int depth = 0;
    int page = 0;
    double top = NAN;
    bool open = true;
    std::string name;
};

// Pages of width x height points with an outline (and named destinations for the items that ask for one).
inline std::string makePdfWithOutline(int pages, const std::vector<OutlineSpec>& items, double width = 612,
                                      double height = 792) {
    // Objects: 1 catalog, 2 pages, 3 outlines root, 4.. pages, then one object per item.
    const int firstPage = 4, firstItem = 4 + pages, n = int(items.size());
    auto ref = [](int obj) { return std::to_string(obj) + " 0 R"; };
    auto num = [](double v) { return std::to_string(v); };
    auto dest = [&](const OutlineSpec& it) {
        return std::isnan(it.top) ? "[" + ref(firstPage + it.page) + " /Fit]"
                                  : "[" + ref(firstPage + it.page) + " /XYZ 0 " + num(it.top) + " 0]";
    };
    std::vector<int> parent(size_t(n), -1), first(size_t(n), -1), last(size_t(n), -1), next(size_t(n), -1),
        prev(size_t(n), -1);
    std::vector<int> stack;  // open ancestors by depth
    int rootFirst = -1, rootLast = -1;
    for (int i = 0; i < n; ++i) {
        stack.resize(size_t(items[size_t(i)].depth));
        const int par = stack.empty() ? -1 : stack.back();
        parent[size_t(i)] = par;
        int& lastOfParent = par < 0 ? rootLast : last[size_t(par)];
        if (lastOfParent >= 0)
            next[size_t(lastOfParent)] = i, prev[size_t(i)] = lastOfParent;
        else
            (par < 0 ? rootFirst : first[size_t(par)]) = i;
        lastOfParent = i;
        stack.push_back(i);
    }
    auto visible = [&](auto&& self, int i) -> int {  // descendants shown when the item is open
        int count = 0;
        for (int k = first[size_t(i)]; k >= 0; k = next[size_t(k)])
            count += 1 + (items[size_t(k)].open ? self(self, k) : 0);
        return count;
    };
    std::string names;
    for (const auto& it : items)
        if (!it.name.empty()) names += "(" + it.name + ") " + dest(it) + " ";

    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R /Outlines 3 0 R" +
                   (names.empty() ? std::string() : " /Names << /Dests << /Names [" + names + "] >> >>") + " >>");
    std::string kids;
    for (int i = 0; i < pages; ++i) kids += ref(firstPage + i) + " ";
    objs.push_back("<< /Type /Pages /Count " + std::to_string(pages) + " /Kids [" + kids + "] >>");
    int top = 0;
    for (int k = rootFirst; k >= 0; k = next[size_t(k)]) top += 1 + (items[size_t(k)].open ? visible(visible, k) : 0);
    objs.push_back(n == 0 ? "<< /Type /Outlines /Count 0 >>"
                          : "<< /Type /Outlines /First " + ref(firstItem + rootFirst) + " /Last " +
                                ref(firstItem + rootLast) + " /Count " + std::to_string(top) + " >>");
    for (int i = 0; i < pages; ++i)
        objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + num(width) + " " + num(height) + "] >>");
    for (int i = 0; i < n; ++i) {
        const auto& it = items[size_t(i)];
        std::string o = "<< /Title (" + it.title + ") /Parent " +
                        (parent[size_t(i)] < 0 ? ref(3) : ref(firstItem + parent[size_t(i)]));
        o += it.name.empty() ? " /Dest " + dest(it) : " /Dest (" + it.name + ")";
        if (prev[size_t(i)] >= 0) o += " /Prev " + ref(firstItem + prev[size_t(i)]);
        if (next[size_t(i)] >= 0) o += " /Next " + ref(firstItem + next[size_t(i)]);
        if (first[size_t(i)] >= 0) {
            const int count = visible(visible, i);
            o += " /First " + ref(firstItem + first[size_t(i)]) + " /Last " + ref(firstItem + last[size_t(i)]) +
                 " /Count " + std::to_string(it.open ? count : -count);
        }
        objs.push_back(o + " >>");
    }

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
    out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
    return out;
}

// A page of makePdfPages: its content stream (Helvetica is /F1) and its annotation dictionaries, where
// {P3} stands for a reference to page 3.
struct FixturePage {
    std::string content;
    std::vector<std::string> annots;
};

// Extra objects for makePdfPages, referred to as {X0}, {X1}… (and pages as {P0}…) in any of the strings.
struct FixtureExtras {
    std::string catalog;    // added to the catalog dictionary
    std::string resources;  // added to every page's resources
    std::string page;       // added to every page's dictionary
    std::vector<std::string> objects;
};

inline std::string makePdfPages(const std::vector<FixturePage>& pages, double width = 612, double height = 792,
                                const FixtureExtras& extras = {}) {
    // Objects: 1 catalog, 2 pages, 3 font, then per page: the page, its content, its annotations; then extras.
    std::vector<int> pageObj;
    int next = 4;
    for (const auto& p : pages) {
        pageObj.push_back(next);
        next += 2 + int(p.annots.size());
    }
    const int firstExtra = next;
    auto ref = [](int obj) { return std::to_string(obj) + " 0 R"; };
    auto fill = [&](std::string a) {
        auto put = [&](const std::string& key, int obj) {
            for (size_t at; (at = a.find(key)) != std::string::npos;) a.replace(at, key.size(), ref(obj));
        };
        for (size_t i = 0; i < pages.size(); ++i) put("{P" + std::to_string(i) + "}", pageObj[i]);
        for (size_t i = 0; i < extras.objects.size(); ++i) put("{X" + std::to_string(i) + "}", firstExtra + int(i));
        return a;
    };
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R " + fill(extras.catalog) + " >>");
    std::string kids;
    for (int o : pageObj) kids += ref(o) + " ";
    objs.push_back("<< /Type /Pages /Count " + std::to_string(pages.size()) + " /Kids [" + kids + "] >>");
    objs.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    for (size_t i = 0; i < pages.size(); ++i) {
        const auto& p = pages[i];
        const int self = pageObj[i];
        std::string annots;
        for (size_t k = 0; k < p.annots.size(); ++k) annots += ref(self + 2 + int(k)) + " ";
        objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + std::to_string(width) + " " +
                       std::to_string(height) + "] /Resources << /Font << /F1 3 0 R >> " + fill(extras.resources) +
                       " >> " + fill(extras.page) + " /Contents " + ref(self + 1) +
                       (annots.empty() ? std::string() : " /Annots [" + annots + "]") + " >>");
        objs.push_back("<< /Length " + std::to_string(p.content.size()) + " >>\nstream\n" + p.content + "\nendstream");
        for (const auto& a : p.annots) objs.push_back(fill(a));
    }
    for (const auto& o : extras.objects) objs.push_back(fill(o));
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
    out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
    return out;
}

}  // namespace lpr::test
