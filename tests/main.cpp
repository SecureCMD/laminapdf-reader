// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <cstdio>
#include <cstring>

#include "check.h"

namespace lpr::test {

namespace {
int failures = 0;
}

std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

void fail(const char* file, int line, const std::string& what) {
    ++failures;
    std::fprintf(stderr, "%s:%d: %s failed\n", file, line, what.c_str());
}

}  // namespace lpr::test

// Runs every test, or those whose name contains the first argument.
int main(int argc, char** argv) {
    using namespace lpr::test;
    int run = 0;
    for (const Case& c : registry()) {
        if (argc > 1 && !std::strstr(c.name, argv[1])) continue;
        const int before = failures;
        c.fn();
        ++run;
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.name);
    }
    std::printf("%d tests, %d failed checks\n", run, failures);
    return failures == 0 && run > 0 ? 0 : 1;
}
