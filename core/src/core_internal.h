// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// For other shared libraries of this repository (canvas), never for the shells.
#pragma once

#include <laminapdf/laminapdf.h>

#include "laminapdf_reader/reader.h"

extern "C" {
lp_context* lpr_core_engine(lpr_core* core);
lpr_status lpr_status_from_engine(lp_status s);
}
