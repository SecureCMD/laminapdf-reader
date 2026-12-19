# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

# The shared document canvas. Shells use only include/laminapdf_reader/canvas.h.
option(LPR_CANVAS_GLES "Build the OpenGL ES 3 backend" ${ANDROID})
option(LPR_CANVAS_METAL "Build the Metal backend" ${APPLE})

add_library(lpr_canvas STATIC
  src/camera.cpp src/canvas.cpp src/comments.cpp src/ink.cpp src/layout.cpp src/pages.cpp src/search.cpp
  src/tiles.cpp)
add_library(LaminaPDFReader::canvas ALIAS lpr_canvas)
target_include_directories(lpr_canvas PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
                                      PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
target_link_libraries(lpr_canvas PUBLIC LaminaPDFReader::core)
find_package(Threads REQUIRED)
target_link_libraries(lpr_canvas PRIVATE Threads::Threads)
if(LPR_CANVAS_GLES)
  target_sources(lpr_canvas PRIVATE backends/gles/gles_backend.cpp)
  target_link_libraries(lpr_canvas PRIVATE GLESv3)
else()
  target_sources(lpr_canvas PRIVATE src/no_gles.cpp)
endif()
if(LPR_CANVAS_METAL)
  enable_language(OBJCXX)
  target_sources(lpr_canvas PRIVATE backends/metal/metal_backend.mm)
  set_source_files_properties(backends/metal/metal_backend.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(lpr_canvas PUBLIC "-framework Metal" "-framework QuartzCore" "-framework Foundation")
else()
  target_sources(lpr_canvas PRIVATE src/no_metal.cpp)
endif()
lpr_warnings(lpr_canvas)
