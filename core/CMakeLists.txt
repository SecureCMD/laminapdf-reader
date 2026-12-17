# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

# The shared application core. Shells use only include/laminapdf_reader/.
add_library(lpr_core STATIC src/reader.cpp)
add_library(LaminaPDFReader::core ALIAS lpr_core)
target_include_directories(lpr_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lpr_core PRIVATE LaminaPDF::laminapdf)
target_compile_definitions(lpr_core PRIVATE LPR_VERSION_STRING="${PROJECT_VERSION}")
lpr_warnings(lpr_core)
