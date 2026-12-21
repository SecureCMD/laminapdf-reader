# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

add_executable(lpr_tests main.cpp test_document.cpp test_canvas.cpp)
target_link_libraries(lpr_tests PRIVATE LaminaPDFReader::canvas)
target_include_directories(lpr_tests PRIVATE ${PROJECT_SOURCE_DIR}/canvas/src ${PROJECT_SOURCE_DIR}/core/src)
target_compile_definitions(lpr_tests PRIVATE LPR_TESTDATA_DIR="${PROJECT_SOURCE_DIR}/testdata")
lpr_warnings(lpr_tests)
add_test(NAME lpr_tests COMMAND lpr_tests)
