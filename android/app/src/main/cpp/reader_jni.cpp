// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// JNI for com.laminapdf.reader.NativeCanvas. The canvas asks for frames from any thread; those requests go
// through a pipe watched by the main thread's looper, so only the main thread calls back into Java.
#include <android/looper.h>
#include <fcntl.h>
#include <jni.h>
#include <laminapdf_reader/canvas.h>
#include <unistd.h>

#include <atomic>
#include <vector>

namespace {

struct Bridge {
    JavaVM* vm = nullptr;
    jobject listener = nullptr;  // global reference to the NativeCanvas
    jmethodID requestFrame = nullptr;
    ALooper* looper = nullptr;
    int pipe[2] = {-1, -1};
    std::atomic<bool> pending{false};
    lpr_core* core = nullptr;
    lpr_canvas* canvas = nullptr;
};

void wake(void* user) {
    auto* b = static_cast<Bridge*>(user);
    if (b->pending.exchange(true)) return;  // one request is enough until it is served
    const char one = 1;
    [[maybe_unused]] ssize_t n = write(b->pipe[1], &one, 1);
}

int onPipe(int fd, int, void* user) {
    auto* b = static_cast<Bridge*>(user);
    char buf[64];
    while (read(fd, buf, sizeof buf) > 0) {
    }
    b->pending = false;
    JNIEnv* env = nullptr;
    if (b->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK && b->listener)
        env->CallVoidMethod(b->listener, b->requestFrame);
    return 1;  // keep watching
}

Bridge* bridge(jlong handle) {
    return reinterpret_cast<Bridge*>(handle);
}

}  // namespace

extern "C" {

JNIEXPORT jlong JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCreate(JNIEnv* env, jobject self, jfloat density) {
    auto* b = new Bridge;
    env->GetJavaVM(&b->vm);
    b->listener = env->NewGlobalRef(self);
    b->requestFrame = env->GetMethodID(env->GetObjectClass(self), "requestFrame", "()V");
    if (pipe2(b->pipe, O_NONBLOCK | O_CLOEXEC) != 0) b->pipe[0] = b->pipe[1] = -1;
    b->looper = ALooper_forThread();
    if (b->looper && b->pipe[0] >= 0) {
        ALooper_acquire(b->looper);
        ALooper_addFd(b->looper, b->pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, onPipe, b);
    }
    lpr_core_create(&b->core);
    lpr_canvas_options o;
    lpr_canvas_options_init(&o);
    o.density = density;
    o.wake = wake;
    o.wake_user = b;
    lpr_canvas_create(b->core, &o, &b->canvas);
    return reinterpret_cast<jlong>(b);
}

// After the GL thread has stopped.
JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeDestroy(JNIEnv* env, jobject, jlong h) {
    Bridge* b = bridge(h);
    lpr_canvas_gpu_detach(b->canvas, 1);
    lpr_canvas_destroy(b->canvas);
    lpr_core_destroy(b->core);
    if (b->looper) {
        ALooper_removeFd(b->looper, b->pipe[0]);
        ALooper_release(b->looper);
    }
    if (b->pipe[0] >= 0) close(b->pipe[0]), close(b->pipe[1]);
    env->DeleteGlobalRef(b->listener);
    delete b;
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeOpenFd(JNIEnv*, jobject, jlong h, jint fd) {
    return lpr_canvas_open_fd(bridge(h)->canvas, fd, nullptr);
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativePageCount(JNIEnv*, jobject, jlong h) {
    return lpr_canvas_page_count(bridge(h)->canvas);
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeGpuAttach(JNIEnv*, jobject, jlong h,
                                                                              jboolean lost) {
    Bridge* b = bridge(h);
    if (lost) lpr_canvas_gpu_detach(b->canvas, 1);
    return lpr_canvas_gpu_attach(b->canvas);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeResize(JNIEnv*, jobject, jlong h, jint w, jint hh) {
    lpr_canvas_resize(bridge(h)->canvas, w, hh);
}

JNIEXPORT jboolean JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeDraw(JNIEnv*, jobject, jlong h, jlong timeNs) {
    return lpr_canvas_draw(bridge(h)->canvas, timeNs) != 0;
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeTouch(JNIEnv* env, jobject, jlong h, jint count,
                                                                          jintArray ids, jfloatArray xy, jlong timeNs,
                                                                          jboolean cancelled) {
    std::vector<jint> idv(size_t(count > 0 ? count : 0));
    std::vector<jfloat> xyv(size_t(count > 0 ? count * 2 : 0));
    if (count > 0) {
        env->GetIntArrayRegion(ids, 0, count, idv.data());
        env->GetFloatArrayRegion(xy, 0, count * 2, xyv.data());
    }
    lpr_canvas_touch(bridge(h)->canvas, count, idv.data(), xyv.data(), timeNs, cancelled);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeStats(JNIEnv* env, jobject, jlong h,
                                                                          jfloatArray out) {
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    lpr_canvas_get_stats(bridge(h)->canvas, &s);
    const jfloat v[] = {s.frame_ms_last,
                        s.frame_ms_p95,
                        s.interval_ms_p95,
                        float(s.frames),
                        float(s.janky_frames),
                        float(s.tiles_cached),
                        float(double(s.cache_bytes) / (1024.0 * 1024.0)),
                        float(s.tiles_queued),
                        float(s.tiles_rendering),
                        float(s.tiles_rendered),
                        s.render_ms_avg,
                        s.upload_ms_last,
                        float(s.pages_loaded),
                        s.zoom,
                        float(s.first_visible_page),
                        float(s.level)};
    const jsize n = jsize(sizeof v / sizeof v[0]);
    if (env->GetArrayLength(out) >= n) env->SetFloatArrayRegion(out, 0, n, v);
}

}  // extern "C"
