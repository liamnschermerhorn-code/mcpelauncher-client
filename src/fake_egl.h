#pragma once

#include <functional>

namespace fake_egl {

    void *eglGetProcAddress(const char *name);

}

struct FakeEGL {

    static void setProcAddrFunction(void *(*fn)(const char *));

    static void installLibrary();

    static void setupGLOverrides();

    // Initialize ANGLE backend. anglePath is the directory containing libEGL.dylib and libGLESv2.dylib.
    // Must be called before installLibrary(). Returns true on success.
    static bool initAngle(const char* anglePath);

    // Prepare CAMetalLayer for ANGLE. Must be called on main thread after window is created.
    static void prepareWindowForAngle(void* nsWindow);

    // Register a callback fired from the thread that calls eglSwapBuffers
    // (Bedrock's render thread, which has the GL context current). Use this
    // to dispatch input events into Bedrock — direct calls from any other
    // thread crash inside ANGLE's thread-local GL state lookups.
    static void setPreSwapCallback(std::function<void()> cb);

};