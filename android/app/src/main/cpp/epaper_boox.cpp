// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// JNI for com.laminapdf.reader.BooxPanel: update modes on BOOX e-paper screens. The firmware adds
// Surface.addEpdc(int[]), which attaches update regions to the next buffer queued on that surface, and
// lists the mode values in android.onyx.ViewUpdateHelper. Both are looked up once, from a native thread,
// and only when the device has them; the app works the same without them.
#include <jni.h>
#include <pthread.h>

#include <initializer_list>

namespace {

struct Panel {
    JavaVM* vm = nullptr;
    jmethodID addEpdc = nullptr;  // Surface.addEpdc([I)V
    jint fast = 0, quality = 0, full = 0;
    jint fastModes[4] = {};  // A2 quality, A2 performance, GU, DU (0 = absent)
};

Panel panel;

jint staticInt(JNIEnv* env, jclass c, const char* name, jint fallback) {
    jfieldID f = env->GetStaticFieldID(c, name, "I");
    if (env->ExceptionCheck() || !f) {
        env->ExceptionClear();
        return fallback;
    }
    return env->GetStaticIntField(c, f);
}

void* lookUp(void*) {
    JNIEnv* env = nullptr;
    if (panel.vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    jclass helper = env->FindClass("android/onyx/ViewUpdateHelper");
    jclass surface = helper ? env->FindClass("android/view/Surface") : nullptr;
    jmethodID add = surface ? env->GetMethodID(surface, "addEpdc", "([I)V") : nullptr;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        add = nullptr;
    }
    if (add && helper) {
        const char* names[4] = {"UI_A2_QUALITY_MODE", "UI_A2_PERFORMANCE_MODE", "UI_GU_MODE", "UI_DU_MODE"};
        for (int i = 0; i < 4; ++i) panel.fastModes[i] = staticInt(env, helper, names[i], 0);
        // Previews: the fastest A2 mode where there is one (smoother motion, coarser while it lasts).
        for (int i : {1, 0, 2})
            if (!panel.fast) panel.fast = panel.fastModes[i];
        panel.quality = staticInt(env, helper, "UI_REGAL_MODE", 0);
        panel.full = staticInt(env, helper, "UI_GC_MODE", 0);
        if (panel.fast && panel.quality && panel.full) panel.addEpdc = add;
    }
    if (helper) env->DeleteLocalRef(helper);
    if (surface) env->DeleteLocalRef(surface);
    panel.vm->DetachCurrentThread();
    return nullptr;
}

}  // namespace

extern "C" {

// Returns whether the update modes can be used. Call once, before any frame.
JNIEXPORT jboolean JNICALL Java_com_laminapdf_reader_BooxPanel_nativeInit(JNIEnv* env, jclass) {
    if (panel.addEpdc) return JNI_TRUE;
    env->GetJavaVM(&panel.vm);
    // The firmware's interfaces are not part of the public SDK; a native thread looks them up.
    pthread_t t;
    if (pthread_create(&t, nullptr, lookUp, nullptr) != 0) return JNI_FALSE;
    pthread_join(t, nullptr);
    return panel.addEpdc ? JNI_TRUE : JNI_FALSE;
}

// Chooses the mode for previews among those the device has (index into Panel::fastModes).
JNIEXPORT jboolean JNICALL Java_com_laminapdf_reader_BooxPanel_nativeSetFast(JNIEnv*, jclass, jint index) {
    if (!panel.addEpdc || index < 0 || index >= 4 || !panel.fastModes[index]) return JNI_FALSE;
    panel.fast = panel.fastModes[index];
    return JNI_TRUE;
}

// Before the buffer is queued: the whole surface gets the mode for this update kind
// (1 fast, 2 quality, 3 full, as lpr_update).
JNIEXPORT jboolean JNICALL Java_com_laminapdf_reader_BooxPanel_nativeMark(JNIEnv* env, jclass, jobject surface,
                                                                          jint width, jint height, jint update) {
    if (!panel.addEpdc || !surface || width <= 0 || height <= 0) return JNI_FALSE;
    const jint mode = update == 1 ? panel.fast : update == 3 ? panel.full : panel.quality;
    const jint entry[5] = {0, 0, width, height, mode};  // left, top, right, bottom, mode
    jintArray a = env->NewIntArray(5);
    if (!a) return JNI_FALSE;
    env->SetIntArrayRegion(a, 0, 5, entry);
    env->CallVoidMethod(surface, panel.addEpdc, a);
    env->DeleteLocalRef(a);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return JNI_FALSE;
    }
    return JNI_TRUE;
}

}  // extern "C"
