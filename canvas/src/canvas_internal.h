// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// For the tests: the canvas with a backend supplied by the caller.
#pragma once

#include <memory>

#include "backend.h"
#include "laminapdf_reader/canvas.h"

namespace lpr::canvas {

void attachBackend(lpr_canvas* canvas, std::unique_ptr<Backend> backend);
// Blocks until the view has nothing queued (beyond what is held back) or rendering, and no page is being
// loaded (tests only).
void waitIdle(lpr_canvas* canvas);

}  // namespace lpr::canvas
