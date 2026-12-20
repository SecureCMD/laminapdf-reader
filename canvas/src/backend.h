// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The thin interface between the compositor and a graphics API. Rectangles are in device pixels with the
// origin at the top left of the canvas.
#pragma once

#include <cstdint>
#include <memory>

namespace lpr::canvas {

class Backend {
public:
    virtual ~Backend() = default;
    // Pixels are LP_PIXEL_NATIVE (premultiplied), stride width * 4. Returns 0 on failure.
    virtual uint32_t createTexture(int width, int height, const void* pixels) = 0;
    virtual void destroyTexture(uint32_t texture) = 0;
    // Forget every GPU object without calling the graphics API (the context is gone).
    virtual void contextLost() = 0;
    virtual void begin(int width, int height, uint32_t argb) = 0;
    virtual void fillRect(int x, int y, int w, int h, uint32_t argb) = 0;
    virtual void drawTexture(uint32_t texture, int x, int y, int w, int h) = 0;
    // A rectangle blended over what is drawn (alpha in the top byte, colour not premultiplied).
    virtual void blendRect(int x, int y, int w, int h, uint32_t argb) { fillRect(x, y, w, h, argb); }
    // Triangles in pixels (x, y per vertex, three vertices each) in one colour (not premultiplied). Normal:
    // blended over the frame by alpha. Darken: each channel becomes the smaller of the colour's and the
    // frame's, which overlapping triangles cannot darken twice (a highlighter on paper).
    virtual void drawTriangles(const float* xy, int vertices, uint32_t argb, bool darken) {
        (void)xy;
        (void)vertices;
        (void)argb;
        (void)darken;
    }
    // Tone for the textures drawn after it in this frame: each colour channel raised to 'gamma' (above 1
    // darkens grey and anti-aliased edges, white and black stay), then saturation scaled around the luma.
    virtual void setTone(float gamma, float saturation) {
        (void)gamma;
        (void)saturation;
    }
    virtual void end() = 0;
};

std::unique_ptr<Backend> createGlesBackend();                   // nullptr where OpenGL ES is not built
std::unique_ptr<Backend> createMetalBackend(void* metalLayer);  // a CAMetalLayer; nullptr where Metal is not built

}  // namespace lpr::canvas
