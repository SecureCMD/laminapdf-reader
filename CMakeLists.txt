# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

cmake_minimum_required(VERSION 3.24)
project(LaminaPDFReader VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LPR_WERROR "Treat warnings as errors" ON)
option(LPR_TESTS "Build the unit tests" ${PROJECT_IS_TOP_LEVEL})
set(LPR_SANITIZE "" CACHE STRING "Sanitizers for Clang/GCC builds, e.g. address,undefined")

list(APPEND CMAKE_MODULE_PATH ${PROJECT_SOURCE_DIR}/cmake)
include(ReaderWarnings)

if(LPR_SANITIZE AND NOT MSVC)
  add_compile_options(-fsanitize=${LPR_SANITIZE} -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${LPR_SANITIZE})
endif()

# The engine, pinned by the submodule. Only its C library is built.
if(NOT EXISTS ${PROJECT_SOURCE_DIR}/external/laminapdf/CMakeLists.txt)
  message(FATAL_ERROR "The engine submodule is missing: run 'git submodule update --init'")
endif()
set(LAMINA_TESTS OFF CACHE BOOL "" FORCE)
set(LAMINA_TOOLS OFF CACHE BOOL "" FORCE)
set(LAMINA_AI_TOOLS OFF CACHE BOOL "" FORCE)
set(LAMINA_INSTALL OFF CACHE BOOL "" FORCE)
set(LAMINA_WERROR ${LPR_WERROR} CACHE BOOL "" FORCE)
add_subdirectory(external/laminapdf EXCLUDE_FROM_ALL)

add_subdirectory(core)
add_subdirectory(canvas)

if(LPR_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
