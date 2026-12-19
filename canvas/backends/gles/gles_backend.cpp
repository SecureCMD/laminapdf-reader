// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// OpenGL ES 3.0 backend: one textured or solid quad per call, pixel rectangles mapped to clip space; solid
// triangles (ink being drawn) from a stream buffer.
#include <GLES3/gl3.h>

#include <memory>

#include "../../src/backend.h"

namespace lpr::canvas {
namespace {

const char* kVertex = R"(#version 300 es
layout(location = 0) in vec2 a_unit;
uniform vec4 u_rect;   // x, y, w, h in pixels
uniform vec2 u_view;   // viewport size in pixels
out vec2 v_uv;
void main() {
    vec2 p = u_rect.xy + a_unit * u_rect.zw;
    gl_Position = vec4(p.x / u_view.x * 2.0 - 1.0, 1.0 - p.y / u_view.y * 2.0, 0.0, 1.0);
    v_uv = a_unit;
})";

const char* kFragment = R"(#version 300 es
precision mediump float;
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec4 u_color;
uniform float u_textured;
uniform vec2 u_tone;  // gamma, saturation
out vec4 o_color;
void main() {
    if (u_textured < 0.5) {
        o_color = u_color;
        return;
    }
    vec4 c = texture(u_tex, v_uv);
    vec3 rgb = pow(c.rgb, vec3(u_tone.x));
    float luma = dot(rgb, vec3(0.299, 0.587, 0.114));
    o_color = vec4(clamp(mix(vec3(luma), rgb, u_tone.y), 0.0, 1.0), c.a);
})";

GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

class GlesBackend final : public Backend {
public:
    bool init() {
        GLuint vs = compile(GL_VERTEX_SHADER, kVertex), fs = compile(GL_FRAGMENT_SHADER, kFragment);
        if (!vs || !fs) return false;
        program_ = glCreateProgram();
        glAttachShader(program_, vs);
        glAttachShader(program_, fs);
        glLinkProgram(program_);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = 0;
        glGetProgramiv(program_, GL_LINK_STATUS, &ok);
        if (!ok) return false;
        uRect_ = glGetUniformLocation(program_, "u_rect");
        uView_ = glGetUniformLocation(program_, "u_view");
        uColor_ = glGetUniformLocation(program_, "u_color");
        uTextured_ = glGetUniformLocation(program_, "u_textured");
        uTex_ = glGetUniformLocation(program_, "u_tex");
        uTone_ = glGetUniformLocation(program_, "u_tone");
        const float unit[] = {0, 0, 1, 0, 0, 1, 1, 1};
        glGenVertexArrays(1, &vao_);
        glBindVertexArray(vao_);
        glGenBuffers(1, &vbo_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER, sizeof unit, unit, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glGenVertexArrays(1, &triVao_);
        glBindVertexArray(triVao_);
        glGenBuffers(1, &triVbo_);
        glBindBuffer(GL_ARRAY_BUFFER, triVbo_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glBindVertexArray(0);
        return true;
    }

    ~GlesBackend() override {
        if (lost_) return;
        if (vbo_) glDeleteBuffers(1, &vbo_);
        if (vao_) glDeleteVertexArrays(1, &vao_);
        if (triVbo_) glDeleteBuffers(1, &triVbo_);
        if (triVao_) glDeleteVertexArrays(1, &triVao_);
        if (program_) glDeleteProgram(program_);
    }

    uint32_t createTexture(int w, int h, const void* pixels) override {
        GLuint t = 0;
        glGenTextures(1, &t);
        if (!t) return 0;
        glBindTexture(GL_TEXTURE_2D, t);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        return t;
    }

    void destroyTexture(uint32_t t) override {
        if (lost_ || !t) return;
        GLuint id = t;
        glDeleteTextures(1, &id);
    }

    void contextLost() override { lost_ = true; }

    void begin(int w, int h, uint32_t argb) override {
        glViewport(0, 0, w, h);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glClearColor(channel(argb, 16), channel(argb, 8), channel(argb, 0), channel(argb, 24));
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(program_);
        glUniform2f(uView_, float(w), float(h));
        glUniform1i(uTex_, 0);
        glUniform2f(uTone_, 1.f, 1.f);
        glActiveTexture(GL_TEXTURE0);
        glBindVertexArray(vao_);
    }

    void fillRect(int x, int y, int w, int h, uint32_t argb) override {
        glUniform1f(uTextured_, 0.f);
        glUniform4f(uColor_, channel(argb, 16), channel(argb, 8), channel(argb, 0), channel(argb, 24));
        quad(x, y, w, h);
    }

    void blendRect(int x, int y, int w, int h, uint32_t argb) override {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        fillRect(x, y, w, h, argb);
        glDisable(GL_BLEND);
    }

    void drawTriangles(const float* xy, int vertices, uint32_t argb, bool darken) override {
        if (!xy || vertices < 3) return;
        glBindVertexArray(triVao_);
        glBindBuffer(GL_ARRAY_BUFFER, triVbo_);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(sizeof(float) * 2 * size_t(vertices)), xy, GL_STREAM_DRAW);
        glUniform1f(uTextured_, 0.f);
        glUniform4f(uRect_, 0.f, 0.f, 1.f, 1.f);  // the vertices are pixels already
        glUniform4f(uColor_, channel(argb, 16), channel(argb, 8), channel(argb, 0), channel(argb, 24));
        glEnable(GL_BLEND);
        if (darken) {
            glBlendEquation(GL_MIN);
            glBlendFunc(GL_ONE, GL_ONE);
        } else {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        glDrawArrays(GL_TRIANGLES, 0, vertices);
        glBlendEquation(GL_FUNC_ADD);
        glDisable(GL_BLEND);
        glBindVertexArray(vao_);
    }

    void drawTexture(uint32_t t, int x, int y, int w, int h) override {
        glUniform1f(uTextured_, 1.f);
        glBindTexture(GL_TEXTURE_2D, t);
        quad(x, y, w, h);
    }

    void setTone(float gamma, float saturation) override { glUniform2f(uTone_, gamma, saturation); }

    void end() override { glBindVertexArray(0); }

private:
    static float channel(uint32_t argb, int shift) { return float((argb >> shift) & 0xFF) / 255.f; }
    void quad(int x, int y, int w, int h) {
        glUniform4f(uRect_, float(x), float(y), float(w), float(h));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    GLuint program_ = 0, vao_ = 0, vbo_ = 0, triVao_ = 0, triVbo_ = 0;
    GLint uRect_ = -1, uView_ = -1, uColor_ = -1, uTextured_ = -1, uTex_ = -1, uTone_ = -1;
    bool lost_ = false;
};

}  // namespace

std::unique_ptr<Backend> createGlesBackend() {
    auto b = std::make_unique<GlesBackend>();
    if (!b->init()) return nullptr;
    return b;
}

}  // namespace lpr::canvas
