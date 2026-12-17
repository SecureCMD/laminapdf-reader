// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "backend.h"

namespace lpr::canvas {

std::unique_ptr<Backend> createGlesBackend() {
    return nullptr;
}

}  // namespace lpr::canvas
