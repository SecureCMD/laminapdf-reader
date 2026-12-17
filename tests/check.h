// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A small self-registering test harness, so the tests need no third-party framework.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace lpr::test {

struct Case {
    const char* name;
    std::function<void()> fn;
};

std::vector<Case>& registry();
void fail(const char* file, int line, const std::string& what);

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

}  // namespace lpr::test

#define LPR_CAT2(a, b) a##b
#define LPR_CAT(a, b) LPR_CAT2(a, b)
#define TEST_CASE(name)                                                                                   \
    static void LPR_CAT(test_fn_, __LINE__)();                                                            \
    static const ::lpr::test::Registrar LPR_CAT(test_reg_, __LINE__)(name, &LPR_CAT(test_fn_, __LINE__)); \
    static void LPR_CAT(test_fn_, __LINE__)()

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) ::lpr::test::fail(__FILE__, __LINE__, "CHECK(" #cond ")"); \
    } while (0)

#define CHECK_EQ(a, b)                                                                        \
    do {                                                                                      \
        if (!((a) == (b))) ::lpr::test::fail(__FILE__, __LINE__, "CHECK_EQ(" #a ", " #b ")"); \
    } while (0)
