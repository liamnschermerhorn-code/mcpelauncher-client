#pragma once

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

};