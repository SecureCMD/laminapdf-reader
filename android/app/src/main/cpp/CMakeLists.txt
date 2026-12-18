# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

# The JNI library of the Android app: a thin layer over the shared core and canvas.
cmake_minimum_required(VERSION 3.24)
project(lpr_android LANGUAGES C CXX)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. reader)

add_library(lpr_jni SHARED reader_jni.cpp epaper_boox.cpp)
target_link_libraries(lpr_jni PRIVATE LaminaPDFReader::canvas android log)
lpr_warnings(lpr_jni)
