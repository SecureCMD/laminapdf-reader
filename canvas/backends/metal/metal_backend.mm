// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Metal backend: draws into a CAMetalLayer, one textured or solid quad per call, pixel rectangles mapped
// to clip space. A frame is one command buffer; end() presents the drawable.
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <memory>
#include <unordered_map>

#include "../../src/backend.h"

#if !__has_feature(objc_arc)
#error "metal_backend.mm needs ARC (-fobjc-arc)"
#endif

namespace lpr::canvas {
namespace {

NSString* const kShaders = @R"(
#include <metal_stdlib>
using namespace metal;

struct Quad {
    float4 rect;   // x, y, w, h in pixels
    float2 view;   // drawable size in pixels
    float2 tone;   // gamma, saturation
    float4 color;  // solid colour, premultiplied
};

struct VOut {
    float4 position [[position]];
    float2 uv;
};

vertex VOut quad_vertex(uint vid [[vertex_id]], constant Quad& q [[buffer(0)]]) {
    const float2 unit = float2(float(vid & 1u), float(vid >> 1));
    const float2 p = q.rect.xy + unit * q.rect.zw;
    VOut o;
    o.position = float4(p.x / q.view.x * 2.0 - 1.0, 1.0 - p.y / q.view.y * 2.0, 0.0, 1.0);
    o.uv = unit;
    return o;
}

vertex VOut tri_vertex(uint vid [[vertex_id]], const device float2* xy [[buffer(1)]], constant Quad& q [[buffer(0)]]) {
    const float2 p = xy[vid];
    VOut o;
    o.position = float4(p.x / q.view.x * 2.0 - 1.0, 1.0 - p.y / q.view.y * 2.0, 0.0, 1.0);
    o.uv = float2(0.0);
    return o;
}

fragment float4 solid_fragment(VOut in [[stage_in]], constant Quad& q [[buffer(0)]]) {
    return q.color;
}

fragment float4 texture_fragment(VOut in [[stage_in]], constant Quad& q [[buffer(0)]],
                                 texture2d<float> tex [[texture(0)]], sampler s [[sampler(0)]]) {
    const float4 c = tex.sample(s, in.uv);
    const float3 rgb = pow(c.rgb, float3(q.tone.x));
    const float luma = dot(rgb, float3(0.299, 0.587, 0.114));
    return float4(clamp(mix(float3(luma), rgb, q.tone.y), 0.0, 1.0), c.a);
}
)";

struct Quad {
    float rect[4];
    float view[2];
    float tone[2];
    float color[4];
};

class MetalBackend final : public Backend {
public:
    explicit MetalBackend(CAMetalLayer* layer) : layer_(layer) {}

    bool init() {
        device_ = layer_.device ? layer_.device : MTLCreateSystemDefaultDevice();
        if (!device_) return false;
        layer_.device = device_;
        layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer_.framebufferOnly = YES;
        queue_ = [device_ newCommandQueue];
        NSError* error = nil;
        id<MTLLibrary> library = [device_ newLibraryWithSource:kShaders options:nil error:&error];
        if (!library || !queue_) return false;
        solid_ = pipeline(library, @"solid_fragment");
        blended_ = pipeline(library, @"solid_fragment", Blend::Over);
        textured_ = pipeline(library, @"texture_fragment");
        triangles_ = pipeline(library, @"solid_fragment", Blend::Over, @"tri_vertex");
        darkest_ = pipeline(library, @"solid_fragment", Blend::Min, @"tri_vertex");
        MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
        sd.minFilter = MTLSamplerMinMagFilterLinear;
        sd.magFilter = MTLSamplerMinMagFilterLinear;
        sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
        sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
        sampler_ = [device_ newSamplerStateWithDescriptor:sd];
        return solid_ && blended_ && textured_ && triangles_ && darkest_ && sampler_;
    }

    uint32_t createTexture(int w, int h, const void* pixels) override {
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:NSUInteger(w)
                                                                                     height:NSUInteger(h)
                                                                                  mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModeShared;
        id<MTLTexture> t = [device_ newTextureWithDescriptor:td];
        if (!t) return 0;
        [t replaceRegion:MTLRegionMake2D(0, 0, NSUInteger(w), NSUInteger(h))
             mipmapLevel:0
               withBytes:pixels
             bytesPerRow:NSUInteger(w) * 4];
        const uint32_t id = ++nextId_ == 0 ? ++nextId_ : nextId_;
        textures_[id] = t;
        return id;
    }

    void destroyTexture(uint32_t t) override { textures_.erase(t); }

    // Metal objects stay valid without a context; dropping them is enough.
    void contextLost() override { textures_.clear(); }

    void begin(int w, int h, uint32_t argb) override {
        view_[0] = float(w);
        view_[1] = float(h);
        tone_[0] = tone_[1] = 1.f;
        const CGSize size = CGSizeMake(w, h);
        if (!CGSizeEqualToSize(layer_.drawableSize, size)) layer_.drawableSize = size;
        drawable_ = [layer_ nextDrawable];  // may wait for a free drawable (back-pressure)
        if (!drawable_) return;
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = drawable_.texture;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor =
            MTLClearColorMake(channel(argb, 16), channel(argb, 8), channel(argb, 0), channel(argb, 24));
        commands_ = [queue_ commandBuffer];
        encoder_ = [commands_ renderCommandEncoderWithDescriptor:pass];
        [encoder_ setFragmentSamplerState:sampler_ atIndex:0];
        current_ = nil;
    }

    void fillRect(int x, int y, int w, int h, uint32_t argb) override {
        if (!encoder_) return;
        use(solid_);
        const float a = channel(argb, 24);
        Quad q = quad(x, y, w, h);
        q.color[0] = channel(argb, 16) * a;
        q.color[1] = channel(argb, 8) * a;
        q.color[2] = channel(argb, 0) * a;
        q.color[3] = a;
        draw(q);
    }

    void blendRect(int x, int y, int w, int h, uint32_t argb) override {
        if (!encoder_) return;
        use(blended_);
        const float a = channel(argb, 24);
        Quad q = quad(x, y, w, h);
        q.color[0] = channel(argb, 16) * a;
        q.color[1] = channel(argb, 8) * a;
        q.color[2] = channel(argb, 0) * a;
        q.color[3] = a;
        draw(q);
    }

    void drawTriangles(const float* xy, int vertices, uint32_t argb, bool darken) override {
        if (!encoder_ || !xy || vertices < 3) return;
        use(darken ? darkest_ : triangles_);
        const float a = channel(argb, 24);
        Quad q = quad(0, 0, 1, 1);
        q.color[0] = channel(argb, 16) * a;
        q.color[1] = channel(argb, 8) * a;
        q.color[2] = channel(argb, 0) * a;
        q.color[3] = a;
        const NSUInteger bytes = sizeof(float) * 2 * NSUInteger(vertices);
        if (bytes <= 4096) {
            [encoder_ setVertexBytes:xy length:bytes atIndex:1];
        } else {
            id<MTLBuffer> b = [device_ newBufferWithBytes:xy length:bytes options:MTLResourceStorageModeShared];
            if (!b) return;
            [encoder_ setVertexBuffer:b offset:0 atIndex:1];
        }
        [encoder_ setVertexBytes:&q length:sizeof q atIndex:0];
        [encoder_ setFragmentBytes:&q length:sizeof q atIndex:0];
        [encoder_ drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:NSUInteger(vertices)];
    }

    void drawTexture(uint32_t t, int x, int y, int w, int h) override {
        if (!encoder_) return;
        auto it = textures_.find(t);
        if (it == textures_.end()) return;
        use(textured_);
        [encoder_ setFragmentTexture:it->second atIndex:0];
        draw(quad(x, y, w, h));
    }

    void setTone(float gamma, float saturation) override {
        tone_[0] = gamma;
        tone_[1] = saturation;
    }

    void end() override {
        if (encoder_) [encoder_ endEncoding];
        if (commands_ && drawable_) {
            [commands_ presentDrawable:drawable_];
            [commands_ commit];
        }
        encoder_ = nil;
        commands_ = nil;
        drawable_ = nil;
    }

private:
    static float channel(uint32_t argb, int shift) { return float((argb >> shift) & 0xFF) / 255.f; }

    enum class Blend { None, Over, Min };

    id<MTLRenderPipelineState> pipeline(id<MTLLibrary> library, NSString* fragment, Blend blend = Blend::None,
                                        NSString* vertex = @"quad_vertex") {
        MTLRenderPipelineDescriptor* pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [library newFunctionWithName:vertex];
        pd.fragmentFunction = [library newFunctionWithName:fragment];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        if (blend == Blend::Min) {  // each channel the darker of the colour and the frame
            pd.colorAttachments[0].blendingEnabled = YES;
            pd.colorAttachments[0].rgbBlendOperation = MTLBlendOperationMin;
            pd.colorAttachments[0].alphaBlendOperation = MTLBlendOperationMin;
        } else if (blend == Blend::Over) {  // premultiplied colour over the frame
            pd.colorAttachments[0].blendingEnabled = YES;
            pd.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
            pd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
            pd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            pd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        }
        NSError* error = nil;
        return [device_ newRenderPipelineStateWithDescriptor:pd error:&error];
    }

    Quad quad(int x, int y, int w, int h) const {
        Quad q{};
        q.rect[0] = float(x);
        q.rect[1] = float(y);
        q.rect[2] = float(w);
        q.rect[3] = float(h);
        q.view[0] = view_[0];
        q.view[1] = view_[1];
        q.tone[0] = tone_[0];
        q.tone[1] = tone_[1];
        return q;
    }

    void use(id<MTLRenderPipelineState> p) {
        if (current_ == p) return;
        [encoder_ setRenderPipelineState:p];
        current_ = p;
    }

    void draw(const Quad& q) {
        [encoder_ setVertexBytes:&q length:sizeof q atIndex:0];
        [encoder_ setFragmentBytes:&q length:sizeof q atIndex:0];
        [encoder_ drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    }

    CAMetalLayer* layer_;
    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLRenderPipelineState> solid_ = nil, blended_ = nil, textured_ = nil, triangles_ = nil, darkest_ = nil;
    id<MTLRenderPipelineState> current_ = nil;
    id<MTLSamplerState> sampler_ = nil;
    id<CAMetalDrawable> drawable_ = nil;
    id<MTLCommandBuffer> commands_ = nil;
    id<MTLRenderCommandEncoder> encoder_ = nil;
    std::unordered_map<uint32_t, id<MTLTexture>> textures_;
    uint32_t nextId_ = 0;
    float view_[2] = {1, 1};
    float tone_[2] = {1, 1};
};

}  // namespace

std::unique_ptr<Backend> createMetalBackend(void* metalLayer) {
    if (!metalLayer) return nullptr;
    auto b = std::make_unique<MetalBackend>((__bridge CAMetalLayer*)metalLayer);
    if (!b->init()) return nullptr;
    return b;
}

}  // namespace lpr::canvas
