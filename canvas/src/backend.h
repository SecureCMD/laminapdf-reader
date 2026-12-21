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
    // Pixels are LP_PIXEL_NATIVE (premultiplied), stride width * 4, with a one-pixel bleed on every
    // side: the texture holds the inner (width - 2) x (height - 2) pixels. Returns 0 on failure.
    virtual uint32_t createTexture(int width, int height, const void* pixels) = 0;
    virtual void destroyTexture(uint32_t texture) = 0;
    // Forget every GPU object without calling the graphics API (the context is gone).
    virtual void contextLost() = 0;
    virtual void begin(int width, int height, uint32_t argb) = 0;
    virtual void fillRect(int x, int y, int w, int h, uint32_t argb) = 0;
    virtual void drawTexture(uint32_t texture, int x, int y, int w, int h) = 0;
    // Tone for the textures drawn after it in this frame: each colour channel raised to 'gamma' (above 1
    // darkens grey and anti-aliased edges, white and black stay), then saturation scaled around the luma.
    virtual void setTone(float gamma, float saturation) {
        (void)gamma;
        (void)saturation;
    }
    // Night mode: textured draws invert their colour channels (the premultiplied alpha stays); solid fills
    // are not affected.
    virtual void setInvert(int on) { (void)on; }
    virtual void end() = 0;
};

std::unique_ptr<Backend> createGlesBackend();  // nullptr where OpenGL ES is not built

}  // namespace lpr::canvas
