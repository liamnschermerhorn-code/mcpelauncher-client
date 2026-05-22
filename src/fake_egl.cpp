#include "fake_egl.h"
#include "gl_core_patch.h"
#include <functional>
#include <map>
#include <pthread.h>

#define __ANDROID__
#include <EGL/egl.h>
#undef __ANDROID__
#include <log.h>
#include <cstring>
#include <cstdio>
#include <dlfcn.h>
#include <game_window.h>
#include <mcpelauncher/linker.h>

#ifdef __APPLE__
// On macOS, glfwGetProcAddress requires a current GL context.
// Fall back to dlsym on the OpenGL framework for context-free resolution.
static void *macOSGetGLSymbol(const char *name) {
    static void *handle = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY);
    if (handle)
        return dlsym(handle, name);
    return nullptr;
}

#include <objc/objc.h>
#include <objc/message.h>
#include <dispatch/dispatch.h>
#include <pthread.h>

// Cached CAMetalLayer — set up once on main thread during window creation
static void* g_cachedMetalLayer = nullptr;

// Prepare the CAMetalLayer on the contentView. MUST run on the macOS main
// thread because it touches NSWindow.contentView and sets the view's layer.
// With the game now on a worker thread, callers from the worker MUST
// dispatch_sync into main. We do that inline here.
static void prepareMetalLayerForWindow_main(void* nsWindow);

void prepareMetalLayerForWindow(void* nsWindow) {
    if (!nsWindow) return;
    if (pthread_main_np()) {
        prepareMetalLayerForWindow_main(nsWindow);
        return;
    }
    dispatch_sync(dispatch_get_main_queue(), ^{
        prepareMetalLayerForWindow_main(nsWindow);
    });
}

static void prepareMetalLayerForWindow_main(void* nsWindow) {
    if (!nsWindow) return;
    // [nsWindow contentView]
    id contentView = ((id(*)(id, SEL))objc_msgSend)((id)nsWindow, sel_registerName("contentView"));
    if (!contentView) return;

    // [contentView setWantsLayer:YES]
    ((void(*)(id, SEL, BOOL))objc_msgSend)(contentView, sel_registerName("setWantsLayer:"), YES);

    // Read contentView bounds in points so we can match drawableSize to it.
    struct CGRect_local { double x, y, w, h; };
    auto bounds = ((CGRect_local(*)(id, SEL))objc_msgSend)(
        contentView, sel_registerName("bounds"));
    fprintf(stderr, "[ANGLE] contentView bounds (points): %.0f x %.0f\n",
            bounds.w, bounds.h);

    // Create a CAMetalLayer and set it as the view's layer.
    // Do NOT call setContentsScale: or setDrawableSize:. macOS picks defaults
    // from the window's backingScaleFactor (= 2.0 on Retina), yielding a
    // 2880x1554 pixel drawable for a 1440x777 point contentView. That matches
    // what glfwGetFramebufferSize reports to the game, so Bedrock's UI lays
    // out inside the drawable bounds instead of rendering off the right edge.
    Class caMetalLayerClass = objc_getClass("CAMetalLayer");
    if (caMetalLayerClass) {
        id metalLayer = ((id(*)(id, SEL))objc_msgSend)((id)caMetalLayerClass, sel_registerName("layer"));
        if (metalLayer) {
            // CAMetalLayer's default contentsScale is 1.0 — it does NOT inherit
            // from the parent window's backingScaleFactor. That means the
            // drawable defaults to frame*1.0 (1440x777) while the game's
            // glfwGetFramebufferSize returns frame*backingScale (2880x1554)
            // via [contentView convertRectToBacking:]. Mismatch → anything
            // the game draws past pixel 1440 is clipped. Match the layer to
            // the window's backing scale so drawable = 2880x1554 = framebuffer.
            id _win = ((id(*)(id, SEL))objc_msgSend)(contentView, sel_registerName("window"));
            double winScale = _win
                ? ((double(*)(id, SEL))objc_msgSend)(_win, sel_registerName("backingScaleFactor"))
                : 2.0;
            ((void(*)(id, SEL, double))objc_msgSend)(
                metalLayer, sel_registerName("setContentsScale:"), winScale);

            // [contentView setLayer:metalLayer]
            ((void(*)(id, SEL, id))objc_msgSend)(contentView, sel_registerName("setLayer:"), metalLayer);
            g_cachedMetalLayer = (void*)metalLayer;

            // Ensure the window forwards key events to this contentView. After
            // we swap in a CAMetalLayer, AppKit can drop the firstResponder
            // chain; explicitly making the contentView first responder
            // restores keyboard input.
            id _winFR = ((id(*)(id, SEL))objc_msgSend)(contentView, sel_registerName("window"));
            if (_winFR) {
                ((BOOL(*)(id, SEL, id))objc_msgSend)(
                    _winFR, sel_registerName("makeFirstResponder:"), contentView);
                fprintf(stderr, "[ANGLE-diag] makeFirstResponder:contentView called\n");
            }

            return;
        }
    }

    // Fallback: use existing layer
    id layer = ((id(*)(id, SEL))objc_msgSend)(contentView, sel_registerName("layer"));
    g_cachedMetalLayer = (void*)layer;
    fprintf(stderr, "[ANGLE] Using existing CALayer=%p from contentView\n", g_cachedMetalLayer);
}

// Get the cached CALayer for ANGLE surface creation (safe to call from any thread)
static void* getCALayerFromNSWindow(void* nsWindow) {
    if (g_cachedMetalLayer) return g_cachedMetalLayer;
    // Should not happen — prepareMetalLayerForWindow should be called first
    fprintf(stderr, "[ANGLE] WARNING: No cached metal layer! Preparing now on current thread...\n");
    prepareMetalLayerForWindow(nsWindow);
    return g_cachedMetalLayer;
}
#endif

// ============================================================================
// ANGLE backend — uses real ANGLE libEGL.dylib + libGLESv2.dylib (Metal)
// ============================================================================

namespace angle_backend {

static bool enabled = false;
static void *eglLib = nullptr;
static void *glesLib = nullptr;

// Real ANGLE EGL function pointers
static EGLDisplay (*real_eglGetDisplay)(EGLNativeDisplayType) = nullptr;
static EGLDisplay (*real_eglGetPlatformDisplay)(unsigned int, void*, const intptr_t*) = nullptr;
static EGLBoolean (*real_eglInitialize)(EGLDisplay, EGLint*, EGLint*) = nullptr;
static EGLBoolean (*real_eglTerminate)(EGLDisplay) = nullptr;
static EGLint (*real_eglGetError)() = nullptr;
static const char* (*real_eglQueryString)(EGLDisplay, EGLint) = nullptr;
static EGLBoolean (*real_eglChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*) = nullptr;
static EGLBoolean (*real_eglGetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint*) = nullptr;
static EGLBoolean (*real_eglGetConfigs)(EGLDisplay, EGLConfig*, EGLint, EGLint*) = nullptr;
static EGLSurface (*real_eglCreateWindowSurface)(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint*) = nullptr;
static EGLSurface (*real_eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*) = nullptr;
static EGLBoolean (*real_eglDestroySurface)(EGLDisplay, EGLSurface) = nullptr;
static EGLContext (*real_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*) = nullptr;
static EGLBoolean (*real_eglDestroyContext)(EGLDisplay, EGLContext) = nullptr;
static EGLBoolean (*real_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = nullptr;
static EGLBoolean (*real_eglSwapBuffers)(EGLDisplay, EGLSurface) = nullptr;
static EGLBoolean (*real_eglSwapInterval)(EGLDisplay, EGLint) = nullptr;
static EGLBoolean (*real_eglQuerySurface)(EGLDisplay, EGLSurface, EGLint, EGLint*) = nullptr;
static void* (*real_eglGetProcAddress)(const char*) = nullptr;
static EGLBoolean (*real_eglBindAPI)(unsigned int) = nullptr;
static EGLBoolean (*real_eglSurfaceAttrib)(EGLDisplay, EGLSurface, EGLint, EGLint) = nullptr;
static EGLSurface (*real_eglGetCurrentSurface)(EGLint) = nullptr;
static EGLDisplay (*real_eglGetCurrentDisplay)() = nullptr;
static EGLContext (*real_eglGetCurrentContext)() = nullptr;
static EGLBoolean (*real_eglWaitClient)() = nullptr;
static EGLBoolean (*real_eglWaitGL)() = nullptr;
static EGLBoolean (*real_eglWaitNative)(EGLint) = nullptr;
static EGLBoolean (*real_eglReleaseThread)() = nullptr;

// ANGLE state
static EGLDisplay angleDisplay = nullptr;
static EGLConfig angleConfig = nullptr;
static EGLContext angleContext = nullptr;
static EGLSurface angleSurface = nullptr;

// ANGLE EGL extension constants
#define EGL_PLATFORM_ANGLE_ANGLE 0x3202
#define EGL_PLATFORM_ANGLE_TYPE_ANGLE 0x3203
#define EGL_PLATFORM_ANGLE_TYPE_METAL_ANGLE 0x3489

#define LOAD_EGL(name) \
    real_##name = (decltype(real_##name))dlsym(eglLib, #name); \
    if (!real_##name) fprintf(stderr, "[ANGLE] Failed to load " #name "\n");

bool init(const char* anglePath) {
    std::string eglPath = std::string(anglePath) + "/libEGL.dylib";
    std::string glesPath = std::string(anglePath) + "/libGLESv2.dylib";

    fprintf(stderr, "[ANGLE] Loading libEGL from: %s\n", eglPath.c_str());
    eglLib = dlopen(eglPath.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!eglLib) {
        fprintf(stderr, "[ANGLE] Failed to load libEGL: %s\n", dlerror());
        return false;
    }

    fprintf(stderr, "[ANGLE] Loading libGLESv2 from: %s\n", glesPath.c_str());
    glesLib = dlopen(glesPath.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!glesLib) {
        fprintf(stderr, "[ANGLE] Failed to load libGLESv2: %s\n", dlerror());
        dlclose(eglLib);
        eglLib = nullptr;
        return false;
    }

    LOAD_EGL(eglGetDisplay)
    LOAD_EGL(eglGetPlatformDisplay)
    LOAD_EGL(eglInitialize)
    LOAD_EGL(eglTerminate)
    LOAD_EGL(eglGetError)
    LOAD_EGL(eglQueryString)
    LOAD_EGL(eglChooseConfig)
    LOAD_EGL(eglGetConfigAttrib)
    LOAD_EGL(eglGetConfigs)
    LOAD_EGL(eglCreateWindowSurface)
    LOAD_EGL(eglCreatePbufferSurface)
    LOAD_EGL(eglDestroySurface)
    LOAD_EGL(eglCreateContext)
    LOAD_EGL(eglDestroyContext)
    LOAD_EGL(eglMakeCurrent)
    LOAD_EGL(eglSwapBuffers)
    LOAD_EGL(eglSwapInterval)
    LOAD_EGL(eglQuerySurface)
    LOAD_EGL(eglGetProcAddress)
    LOAD_EGL(eglBindAPI)
    LOAD_EGL(eglSurfaceAttrib)
    LOAD_EGL(eglGetCurrentSurface)
    LOAD_EGL(eglGetCurrentDisplay)
    LOAD_EGL(eglGetCurrentContext)
    LOAD_EGL(eglWaitClient)
    LOAD_EGL(eglWaitGL)
    LOAD_EGL(eglWaitNative)
    LOAD_EGL(eglReleaseThread)

    if (!real_eglGetPlatformDisplay || !real_eglInitialize || !real_eglChooseConfig ||
        !real_eglCreateContext || !real_eglMakeCurrent || !real_eglGetProcAddress) {
        fprintf(stderr, "[ANGLE] Missing critical EGL functions\n");
        return false;
    }

    // Initialize ANGLE with Metal backend
    const intptr_t displayAttribs[] = {
        EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_METAL_ANGLE,
        EGL_NONE
    };
    angleDisplay = real_eglGetPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE, nullptr, displayAttribs);
    if (!angleDisplay) {
        fprintf(stderr, "[ANGLE] eglGetPlatformDisplay failed\n");
        return false;
    }

    EGLint major, minor;
    if (!real_eglInitialize(angleDisplay, &major, &minor)) {
        fprintf(stderr, "[ANGLE] eglInitialize failed: 0x%x\n", real_eglGetError());
        return false;
    }
    fprintf(stderr, "[ANGLE] Initialized EGL %d.%d (Metal backend)\n", major, minor);

    const char* vendor = real_eglQueryString(angleDisplay, EGL_VENDOR);
    const char* version = real_eglQueryString(angleDisplay, EGL_VERSION);
    fprintf(stderr, "[ANGLE] Vendor: %s\n", vendor ? vendor : "(null)");
    fprintf(stderr, "[ANGLE] Version: %s\n", version ? version : "(null)");

    // Choose config for GLES 3.0 with RGBA8888 + depth + stencil
    const EGLint configAttribs[] = {
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24,
        EGL_STENCIL_SIZE, 8,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_NONE
    };
    EGLint numConfigs;
    if (!real_eglChooseConfig(angleDisplay, configAttribs, &angleConfig, 1, &numConfigs) || numConfigs == 0) {
        fprintf(stderr, "[ANGLE] eglChooseConfig failed: 0x%x (numConfigs=%d)\n",
                real_eglGetError(), numConfigs);
        return false;
    }
    fprintf(stderr, "[ANGLE] Chose config: %p (numConfigs=%d)\n", angleConfig, numConfigs);

    enabled = true;
    return true;
}

// Map from GameWindow* -> ANGLE EGLSurface
static std::unordered_map<void*, EGLSurface> surfaceMap;

// Pre-created surface (created on main thread to avoid deadlock)
static EGLSurface preCreatedSurface = nullptr;

// Pre-create the ANGLE window surface on the main thread.
// ANGLE's Metal backend internally dispatches to main for CALayer ops,
// so this MUST be called from the main thread before the render thread starts.
bool preCreateWindowSurface(void* caLayer) {
    if (!enabled || !caLayer) return false;

    fprintf(stderr, "[ANGLE] Pre-creating window surface on main thread (CALayer=%p)\n", caLayer);

    preCreatedSurface = real_eglCreateWindowSurface(
        angleDisplay, angleConfig, (EGLNativeWindowType)caLayer, nullptr);

    if (!preCreatedSurface) {
        fprintf(stderr, "[ANGLE] Pre-create eglCreateWindowSurface failed: 0x%x\n",
                real_eglGetError());
        return false;
    }

    fprintf(stderr, "[ANGLE] Pre-created window surface: %p\n", preCreatedSurface);
    return true;
}

} // namespace angle_backend

// ============================================================================
// Fake EGL namespace — dispatches to either ANGLE or legacy GLFW backend
// ============================================================================

namespace fake_egl {

static thread_local EGLSurface currentDrawSurface;
static void *(*hostProcAddrFn)(const char *);
static std::unordered_map<std::string, void*> hostProcOverrides;

// Host GL's original glGetString, saved before we override it
static const unsigned char* (*s_hostGlGetString)(unsigned int) = nullptr;
static const unsigned char* (*s_hostGlGetStringi)(unsigned int, unsigned int) = nullptr;
static void (*s_hostGlGetIntegerv)(unsigned int, int*) = nullptr;
static std::string s_cachedExtensions;

// Sentinel for surfaces created without a real window
static char fakeSurfaceSentinel = 0;
static EGLSurface fakeSurface = (EGLSurface)&fakeSurfaceSentinel;

static bool isRealWindowSurface(EGLSurface surface) {
    return surface && surface != fakeSurface;
}

EGLBoolean eglInitialize(EGLDisplay display, EGLint *major, EGLint *minor) {
    fprintf(stderr, ">>> FakeEGL::eglInitialize called! display=%p (ANGLE=%d)\n",
            (void*)display, angle_backend::enabled);
    if (angle_backend::enabled) {
        // Already initialized during angle_backend::init()
        if (major) *major = 1;
        if (minor) *minor = 5;
        return EGL_TRUE;
    }
    Log::info("FakeEGL", "eglInitialize");
    if (major) *major = 1;
    if (minor) *minor = 5;
    return EGL_TRUE;
}

EGLBoolean eglTerminate(EGLDisplay display) {
    return EGL_TRUE;
}

EGLint eglGetError() {
    if (angle_backend::enabled && angle_backend::real_eglGetError) {
        return angle_backend::real_eglGetError();
    }
    return EGL_SUCCESS;
}

char const * eglQueryString(EGLDisplay display, EGLint name) {
    if (angle_backend::enabled && angle_backend::real_eglQueryString) {
        const char* result = angle_backend::real_eglQueryString(angle_backend::angleDisplay, name);
        fprintf(stderr, ">>> eglQueryString(0x%x) => %s [ANGLE]\n", name, result ? result : "(null)");
        return result;
    }
    const char* result = nullptr;
    if (name == EGL_VENDOR)
        result = "mcpelauncher";
    else if (name == EGL_VERSION)
        result = "1.5 mcpelauncher";
    else if (name == EGL_EXTENSIONS)
        result = "EGL_KHR_create_context EGL_KHR_surfaceless_context EGL_KHR_gl_colorspace EGL_ANDROID_native_fence_sync EGL_KHR_fence_sync EGL_KHR_image_base";
    else if (name == EGL_CLIENT_APIS)
        result = "OpenGL_ES";
    fprintf(stderr, ">>> eglQueryString(0x%x) => %s\n", name, result ? result : "(null)");
    return result;
}

EGLDisplay eglGetDisplay(EGLNativeDisplayType dp) {
    fprintf(stderr, ">>> FakeEGL::eglGetDisplay called! (ANGLE=%d)\n", angle_backend::enabled);
    if (angle_backend::enabled) {
        return angle_backend::angleDisplay;
    }
    Log::info("FakeEGL", "eglGetDisplay");
    return (EGLDisplay *) 1;
}

EGLDisplay eglGetCurrentDisplay() {
    if (angle_backend::enabled && angle_backend::real_eglGetCurrentDisplay) {
        return angle_backend::real_eglGetCurrentDisplay();
    }
    return (EGLDisplay *) 1;
}

EGLContext eglGetCurrentContext() {
    if (angle_backend::enabled && angle_backend::real_eglGetCurrentContext) {
        return angle_backend::real_eglGetCurrentContext();
    }
    return (EGLContext *) (currentDrawSurface ? 1 : 0);
}

EGLBoolean eglChooseConfig(EGLDisplay display, EGLint const *attrib_list, EGLConfig *configs, EGLint config_size, EGLint *num_config) {
    fprintf(stderr, ">>> eglChooseConfig called! (ANGLE=%d)\n", angle_backend::enabled);
    if (angle_backend::enabled) {
        if (configs && config_size > 0)
            configs[0] = angle_backend::angleConfig;
        *num_config = 1;
        return EGL_TRUE;
    }
    if (configs && config_size > 0)
        configs[0] = (EGLConfig)1;
    *num_config = 1;
    return EGL_TRUE;
}

EGLBoolean eglGetConfigAttrib(EGLDisplay display, EGLConfig config, EGLint attribute, EGLint * value) {
    if (angle_backend::enabled && angle_backend::real_eglGetConfigAttrib) {
        return angle_backend::real_eglGetConfigAttrib(angle_backend::angleDisplay,
                                                       angle_backend::angleConfig, attribute, value);
    }
    if (value) {
        switch (attribute) {
            case EGL_NATIVE_VISUAL_ID:   *value = 1; break;
            case EGL_SURFACE_TYPE:       *value = EGL_WINDOW_BIT | EGL_PBUFFER_BIT; break;
            case EGL_RENDERABLE_TYPE:    *value = EGL_OPENGL_ES2_BIT; break;
            case EGL_RED_SIZE:           *value = 8; break;
            case EGL_GREEN_SIZE:         *value = 8; break;
            case EGL_BLUE_SIZE:          *value = 8; break;
            case EGL_ALPHA_SIZE:         *value = 8; break;
            case EGL_DEPTH_SIZE:         *value = 24; break;
            case EGL_STENCIL_SIZE:       *value = 8; break;
            case EGL_BUFFER_SIZE:        *value = 32; break;
            case EGL_CONFIG_ID:          *value = 1; break;
            default:                     *value = 0; break;
        }
    }
    return EGL_TRUE;
}

EGLSurface eglCreateWindowSurface(EGLDisplay display, EGLConfig config, EGLNativeWindowType native_window, EGLint const * attrib_list) {
    Log::info("FakeEGL", "eglCreateWindowSurface window=%p (ANGLE=%d)", (void*)native_window, angle_backend::enabled);

    if (angle_backend::enabled) {
        if (!native_window) {
            Log::info("FakeEGL", "eglCreateWindowSurface: NULL window, creating pbuffer");
            const EGLint pbAttribs[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
            EGLSurface pbSurface = angle_backend::real_eglCreatePbufferSurface(
                angle_backend::angleDisplay, angle_backend::angleConfig, pbAttribs);
            fprintf(stderr, "[ANGLE] Created pbuffer surface: %p\n", pbSurface);
            return pbSurface;
        }
        // Use the pre-created surface if available (created on main thread
        // during prepareWindowForAngle to avoid deadlock)
        EGLSurface surface = nullptr;
        if (angle_backend::preCreatedSurface) {
            surface = angle_backend::preCreatedSurface;
            angle_backend::preCreatedSurface = nullptr; // consume it
            fprintf(stderr, "[ANGLE] Using pre-created window surface: %p\n", surface);
        } else {
            // Fallback: try creating directly (may deadlock if not on main thread)
            GameWindow* gameWindow = (GameWindow*)native_window;
            void* nsWindow = gameWindow->getNativeWindow();
#ifdef __APPLE__
            void* caLayer = getCALayerFromNSWindow(nsWindow);
            fprintf(stderr, "[ANGLE] Creating window surface directly: CALayer=%p\n", caLayer);
            if (caLayer) {
                surface = angle_backend::real_eglCreateWindowSurface(
                    angle_backend::angleDisplay, angle_backend::angleConfig,
                    (EGLNativeWindowType)caLayer, attrib_list);
            }
#else
            surface = angle_backend::real_eglCreateWindowSurface(
                angle_backend::angleDisplay, angle_backend::angleConfig,
                (EGLNativeWindowType)nsWindow, attrib_list);
#endif
        }
        if (!surface) {
            fprintf(stderr, "[ANGLE] eglCreateWindowSurface failed: 0x%x\n",
                    angle_backend::real_eglGetError());
            return nullptr;
        }
        fprintf(stderr, "[ANGLE] Window surface ready: %p\n", surface);
        angle_backend::surfaceMap[(void*)native_window] = surface;
        angle_backend::angleSurface = surface;
        // Return the GameWindow* as the surface handle (for our internal tracking)
        return (EGLSurface)native_window;
    }

    if (!native_window) {
        Log::info("FakeEGL", "eglCreateWindowSurface: NULL window, returning fake surface %p", fakeSurface);
        return fakeSurface;
    }
    return native_window;
}

EGLBoolean eglDestroySurface(EGLDisplay display, EGLSurface surface) {
    if (angle_backend::enabled) {
        auto it = angle_backend::surfaceMap.find((void*)surface);
        if (it != angle_backend::surfaceMap.end()) {
            angle_backend::real_eglDestroySurface(angle_backend::angleDisplay, it->second);
            angle_backend::surfaceMap.erase(it);
        }
    }
    return EGL_TRUE;
}

EGLContext eglCreateContext(EGLDisplay display, EGLConfig config, EGLContext share_context, EGLint const * attrib_list) {
    fprintf(stderr, ">>> eglCreateContext called! config=%p share=%p (ANGLE=%d)\n",
            (void*)config, (void*)share_context, angle_backend::enabled);

    if (angle_backend::enabled) {
        const EGLint contextAttribs[] = {
            EGL_CONTEXT_CLIENT_VERSION, 3,
            EGL_NONE
        };
        EGLContext realShareCtx = EGL_NO_CONTEXT;
        if (share_context && share_context != EGL_NO_CONTEXT) {
            realShareCtx = angle_backend::angleContext;
        }
        EGLContext ctx = angle_backend::real_eglCreateContext(
            angle_backend::angleDisplay, angle_backend::angleConfig,
            realShareCtx, contextAttribs);
        if (!ctx) {
            fprintf(stderr, "[ANGLE] eglCreateContext failed: 0x%x\n",
                    angle_backend::real_eglGetError());
            return nullptr;
        }
        fprintf(stderr, "[ANGLE] Created context: %p\n", ctx);
        if (!angle_backend::angleContext) {
            angle_backend::angleContext = ctx;
        }
        return ctx;
    }

    Log::info("FakeEGL", "eglCreateContext share=%p", (void*)share_context);
    return (EGLContext *) 1;
}

EGLBoolean eglDestroyContext(EGLDisplay display, EGLContext context) {
    if (angle_backend::enabled && context) {
        angle_backend::real_eglDestroyContext(angle_backend::angleDisplay, context);
    }
    return EGL_TRUE;
}

EGLBoolean eglMakeCurrent(EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context) {
    fprintf(stderr, ">>> eglMakeCurrent called! draw=%p read=%p ctx=%p (ANGLE=%d)\n",
            (void*)draw, (void*)read, (void*)context, angle_backend::enabled);

    if (angle_backend::enabled) {
        EGLSurface realDraw = EGL_NO_SURFACE;
        EGLSurface realRead = EGL_NO_SURFACE;

        if (draw) {
            auto it = angle_backend::surfaceMap.find((void*)draw);
            if (it != angle_backend::surfaceMap.end()) {
                realDraw = it->second;
            } else {
                realDraw = draw;  // Might be a pbuffer surface
            }
        }
        if (read) {
            auto it = angle_backend::surfaceMap.find((void*)read);
            if (it != angle_backend::surfaceMap.end()) {
                realRead = it->second;
            } else {
                realRead = read;
            }
        }

        EGLBoolean result = angle_backend::real_eglMakeCurrent(
            angle_backend::angleDisplay, realDraw, realRead, context);
        if (!result) {
            fprintf(stderr, "[ANGLE] eglMakeCurrent failed: 0x%x\n",
                    angle_backend::real_eglGetError());
        } else {
            fprintf(stderr, "[ANGLE] eglMakeCurrent OK (realDraw=%p, ctx=%p)\n",
                    realDraw, context);
            // Verify GL context is valid after first successful make current
            if (context && realDraw) {
                static bool verified = false;
                if (!verified) {
                    verified = true;
                    auto glGetStr = (const unsigned char* (*)(unsigned int))
                        angle_backend::real_eglGetProcAddress("glGetString");
                    if (glGetStr) {
                        const unsigned char* renderer = glGetStr(0x1F01);
                        const unsigned char* version = glGetStr(0x1F02);
                        const unsigned char* vendor = glGetStr(0x1F00);
                        fprintf(stderr, "[ANGLE] GL_RENDERER: %s\n",
                                renderer ? (const char*)renderer : "(null)");
                        fprintf(stderr, "[ANGLE] GL_VERSION: %s\n",
                                version ? (const char*)version : "(null)");
                        fprintf(stderr, "[ANGLE] GL_VENDOR: %s\n",
                                vendor ? (const char*)vendor : "(null)");
                    }
                    auto glGetErr = (unsigned int (*)())
                        angle_backend::real_eglGetProcAddress("glGetError");
                    if (glGetErr) {
                        unsigned int err = glGetErr();
                        fprintf(stderr, "[ANGLE] glGetError after context setup: 0x%x\n", err);
                    }
                }
            }
        }
        currentDrawSurface = draw;
        return result;
    }

    Log::info("FakeEGL", "eglMakeCurrent draw=%p ctx=%p", (void*)draw, (void*)context);
    currentDrawSurface = draw;
    if (isRealWindowSurface(draw)) {
        ((GameWindow *) draw)->makeCurrent();
        Log::info("FakeEGL", "eglMakeCurrent: GL context now current on thread");
#ifdef __APPLE__
        static thread_local unsigned int defaultVAO = 0;
        if (!defaultVAO) {
            auto glGenVertexArrays = (void (*)(int, unsigned int*))
                (hostProcAddrFn("glGenVertexArrays"));
            auto glBindVertexArray = (void (*)(unsigned int))
                (hostProcAddrFn("glBindVertexArray"));
            if (!glGenVertexArrays)
                glGenVertexArrays = (void (*)(int, unsigned int*))macOSGetGLSymbol("glGenVertexArrays");
            if (!glBindVertexArray)
                glBindVertexArray = (void (*)(unsigned int))macOSGetGLSymbol("glBindVertexArray");
            if (glGenVertexArrays && glBindVertexArray) {
                glGenVertexArrays(1, &defaultVAO);
                glBindVertexArray(defaultVAO);
                Log::info("FakeEGL", "Created and bound default VAO %u", defaultVAO);
            }
        }
#endif
    }
    return EGL_TRUE;
}

static std::function<void()> g_preSwapCallback;

EGLBoolean eglSwapBuffers(EGLDisplay display, EGLSurface surface) {
    static int swapCount = 0;
    swapCount++;
    if (swapCount <= 5 || swapCount % 300 == 0)
        fprintf(stderr, ">>> eglSwapBuffers #%d (surface=%p, ANGLE=%d, tid=%p)\n",
                swapCount, (void*)surface, angle_backend::enabled,
                (void*)pthread_self());
    // Pre-swap hook: runs on the render thread (the one with GL context
    // current). Used to dispatch input events into Bedrock, which can't be
    // done from any other thread (ANGLE TLS lookups crash).
    if (g_preSwapCallback) {
        try {
            g_preSwapCallback();
        } catch (const std::exception &e) {
            fprintf(stderr, "[FakeEGL] preSwap callback threw: %s\n", e.what());
        } catch (...) {
            fprintf(stderr, "[FakeEGL] preSwap callback threw (unknown)\n");
        }
    }
    if (angle_backend::enabled) {
        auto it = angle_backend::surfaceMap.find((void*)surface);
        EGLSurface realSurface = (it != angle_backend::surfaceMap.end()) ? it->second : surface;
        EGLBoolean result = angle_backend::real_eglSwapBuffers(angle_backend::angleDisplay, realSurface);
        if (!result && swapCount <= 5) {
            fprintf(stderr, "[ANGLE] eglSwapBuffers FAILED: 0x%x\n",
                    angle_backend::real_eglGetError());
        }
        return result;
    }
    if (isRealWindowSurface(surface))
        ((GameWindow *) surface)->swapBuffers();
    return EGL_TRUE;
}

EGLBoolean eglSwapInterval(EGLDisplay display, EGLint interval) {
    if (angle_backend::enabled) {
        return angle_backend::real_eglSwapInterval(angle_backend::angleDisplay, interval);
    }
    if (isRealWindowSurface(currentDrawSurface))
        ((GameWindow *) currentDrawSurface)->setSwapInterval(interval);
    return EGL_TRUE;
}

EGLBoolean eglQuerySurface(EGLDisplay display, EGLSurface surface, EGLint attribute, EGLint *value) {
    if (angle_backend::enabled) {
        auto it = angle_backend::surfaceMap.find((void*)surface);
        EGLSurface realSurface = (it != angle_backend::surfaceMap.end()) ? it->second : surface;
        return angle_backend::real_eglQuerySurface(angle_backend::angleDisplay, realSurface, attribute, value);
    }
    if (attribute == EGL_WIDTH || attribute == EGL_HEIGHT) {
        if (isRealWindowSurface(surface)) {
            int w, h;
            ((GameWindow *) surface)->getWindowSize(w, h);
            *value = (attribute == EGL_WIDTH ? w : h);
        } else {
            *value = 1;
        }
        return EGL_TRUE;
    }
    Log::warn("FakeEGL", "eglQuerySurface %x", attribute);
    return EGL_TRUE;
}

EGLBoolean eglBindAPI(EGLenum api) {
    if (angle_backend::enabled && angle_backend::real_eglBindAPI) {
        return angle_backend::real_eglBindAPI(api);
    }
    Log::info("FakeEGL", "eglBindAPI(0x%x)", api);
    return EGL_TRUE;
}

EGLBoolean eglSurfaceAttrib(EGLDisplay display, EGLSurface surface, EGLint attribute, EGLint value) {
    if (angle_backend::enabled && angle_backend::real_eglSurfaceAttrib) {
        auto it = angle_backend::surfaceMap.find((void*)surface);
        EGLSurface realSurface = (it != angle_backend::surfaceMap.end()) ? it->second : surface;
        return angle_backend::real_eglSurfaceAttrib(angle_backend::angleDisplay, realSurface, attribute, value);
    }
    return EGL_TRUE;
}

EGLBoolean eglGetConfigs(EGLDisplay display, EGLConfig *configs, EGLint config_size, EGLint *num_config) {
    if (angle_backend::enabled && angle_backend::real_eglGetConfigs) {
        return angle_backend::real_eglGetConfigs(angle_backend::angleDisplay, configs, config_size, num_config);
    }
    if (num_config) *num_config = 1;
    if (configs && config_size > 0)
        configs[0] = (EGLConfig)1;
    return EGL_TRUE;
}

EGLSurface eglGetCurrentSurface(EGLint readdraw) {
    if (angle_backend::enabled && angle_backend::real_eglGetCurrentSurface) {
        return angle_backend::real_eglGetCurrentSurface(readdraw);
    }
    return currentDrawSurface;
}

EGLSurface eglCreatePbufferSurface(EGLDisplay display, EGLConfig config, EGLint const *attrib_list) {
    if (angle_backend::enabled) {
        EGLSurface surface = angle_backend::real_eglCreatePbufferSurface(
            angle_backend::angleDisplay, angle_backend::angleConfig, attrib_list);
        fprintf(stderr, "[ANGLE] Created pbuffer surface: %p\n", surface);
        return surface;
    }
    Log::info("FakeEGL", "eglCreatePbufferSurface");
    return fakeSurface;
}

EGLBoolean eglWaitClient() {
    if (angle_backend::enabled && angle_backend::real_eglWaitClient)
        return angle_backend::real_eglWaitClient();
    return EGL_TRUE;
}

EGLBoolean eglWaitGL() {
    if (angle_backend::enabled && angle_backend::real_eglWaitGL)
        return angle_backend::real_eglWaitGL();
    return EGL_TRUE;
}

EGLBoolean eglWaitNative(EGLint engine) {
    if (angle_backend::enabled && angle_backend::real_eglWaitNative)
        return angle_backend::real_eglWaitNative(engine);
    return EGL_TRUE;
}

EGLBoolean eglReleaseThread() {
    if (angle_backend::enabled && angle_backend::real_eglReleaseThread)
        return angle_backend::real_eglReleaseThread();
    return EGL_TRUE;
}

static std::unordered_map<std::string, void*>& getEglFuncMap() {
    static std::unordered_map<std::string, void*> m = {
        {"eglInitialize", (void*)eglInitialize},
        {"eglTerminate", (void*)eglTerminate},
        {"eglGetError", (void*)eglGetError},
        {"eglQueryString", (void*)eglQueryString},
        {"eglGetDisplay", (void*)eglGetDisplay},
        {"eglGetCurrentDisplay", (void*)eglGetCurrentDisplay},
        {"eglGetCurrentContext", (void*)eglGetCurrentContext},
        {"eglChooseConfig", (void*)eglChooseConfig},
        {"eglGetConfigAttrib", (void*)eglGetConfigAttrib},
        {"eglCreateWindowSurface", (void*)eglCreateWindowSurface},
        {"eglDestroySurface", (void*)eglDestroySurface},
        {"eglCreateContext", (void*)eglCreateContext},
        {"eglDestroyContext", (void*)eglDestroyContext},
        {"eglMakeCurrent", (void*)eglMakeCurrent},
        {"eglSwapBuffers", (void*)eglSwapBuffers},
        {"eglSwapInterval", (void*)eglSwapInterval},
        {"eglQuerySurface", (void*)eglQuerySurface},
        {"eglGetProcAddress", (void*)eglGetProcAddress},
        {"eglBindAPI", (void*)eglBindAPI},
        {"eglSurfaceAttrib", (void*)eglSurfaceAttrib},
        {"eglGetConfigs", (void*)eglGetConfigs},
        {"eglGetCurrentSurface", (void*)eglGetCurrentSurface},
        {"eglCreatePbufferSurface", (void*)eglCreatePbufferSurface},
        {"eglWaitClient", (void*)eglWaitClient},
        {"eglWaitGL", (void*)eglWaitGL},
        {"eglWaitNative", (void*)eglWaitNative},
        {"eglReleaseThread", (void*)eglReleaseThread},
    };
    return m;
}

// Map GLES OES/EXT names to desktop GL core (legacy path only)
static const char* mapGLESExtToCore(const char *name) {
    static const std::unordered_map<std::string, const char*> mapping = {
        {"glBindVertexArrayOES", "glBindVertexArray"},
        {"glDeleteVertexArraysOES", "glDeleteVertexArrays"},
        {"glGenVertexArraysOES", "glGenVertexArrays"},
        {"glIsVertexArrayOES", "glIsVertexArray"},
        {"glDrawArraysInstancedOES", "glDrawArraysInstanced"},
        {"glDrawElementsInstancedOES", "glDrawElementsInstanced"},
        {"glVertexAttribDivisorOES", "glVertexAttribDivisor"},
        {"glTexImage3DOES", "glTexImage3D"},
        {"glTexSubImage3DOES", "glTexSubImage3D"},
        {"glCompressedTexImage3DOES", "glCompressedTexImage3D"},
        {"glCompressedTexSubImage3DOES", "glCompressedTexSubImage3D"},
        {"glTexStorage2DEXT", "glTexStorage2D"},
        {"glTexStorage3DEXT", "glTexStorage3D"},
        {"glDrawBuffersNV", "glDrawBuffers"},
        {"glGenQueriesNV", "glGenQueries"},
        {"glDeleteQueriesNV", "glDeleteQueries"},
        {"glBeginQueryNV", "glBeginQuery"},
        {"glEndQueryNV", "glEndQuery"},
        {"glGetQueryObjectivNV", "glGetQueryObjectiv"},
        {"glGetQueryObjectui64vNV", "glGetQueryObjectui64v"},
        {"glQueryCounterNV", "glQueryCounter"},
        {"glBlitFramebufferANGLE", "glBlitFramebuffer"},
        {"glRenderbufferStorageMultisampleANGLE", "glRenderbufferStorageMultisample"},
        {"glGetProgramBinaryOES", "glGetProgramBinary"},
        {"glProgramBinaryOES", "glProgramBinary"},
        {"glDrawArraysIndirectEXT", "glDrawArraysIndirect"},
        {"glDrawElementsIndirectEXT", "glDrawElementsIndirect"},
        {"glMultiDrawArraysIndirectEXT", "glMultiDrawArraysIndirect"},
        {"glMultiDrawElementsIndirectEXT", "glMultiDrawElementsIndirect"},
        {"glDebugMessageControlKHR", "glDebugMessageControl"},
        {"glDebugMessageInsertKHR", "glDebugMessageInsert"},
        {"glDebugMessageCallbackKHR", "glDebugMessageCallback"},
        {"glGetDebugMessageLogKHR", "glGetDebugMessageLog"},
        {"glObjectLabelEXT", "glObjectLabel"},
        {"glCopyImageSubDataEXT", "glCopyImageSubData"},
        {"glDiscardFramebufferEXT", "glInvalidateFramebuffer"},
        {"glQueryCounterEXT", "glQueryCounter"},
        {"glGetQueryObjectivEXT", "glGetQueryObjectiv"},
        {"glGetQueryObjecti64vEXT", "glGetQueryObjecti64v"},
        {"glGetQueryObjectui64vEXT", "glGetQueryObjectui64v"},
    };
    auto it = mapping.find(name);
    return it != mapping.end() ? it->second : nullptr;
}

void *eglGetProcAddress(const char *name) {
    // Check our fake EGL functions first
    auto& eglMap = getEglFuncMap();
    auto eit = eglMap.find(name);
    if (eit != eglMap.end()) {
        return eit->second;
    }

    if (angle_backend::enabled) {
        // With ANGLE, resolve GL functions directly from ANGLE
        void* result = (void*)angle_backend::real_eglGetProcAddress(name);
        if (!result)
            result = dlsym(angle_backend::glesLib, name);
        if (!result)
            result = dlsym(angle_backend::eglLib, name);
#ifdef __APPLE__
        // dlsym on ANGLE libs can leak through to system OpenGL.framework
        // via ANGLE's dependency chain. Filter out any pointers that resolve
        // to system OpenGL — these are desktop GL functions not available in GLES.
        if (result) {
            Dl_info dli;
            if (dladdr(result, &dli) && dli.dli_fname) {
                // Check if the resolved address is NOT in ANGLE's libraries
                // (ANGLE entry points have names like GL_FuncName or EGL_FuncName)
                bool isAngle = strstr(dli.dli_fname, "/angle/") != nullptr;
                if (!isAngle) {
                    fprintf(stderr, "[ANGLE] Blocked system GL leak: eglGetProcAddress(\"%s\") => %p in %s\n",
                            name, result, dli.dli_fname);
                    result = nullptr;
                }
            }
        }
#endif
        if (!result)
            Log::warn("FakeEGL", "eglGetProcAddress(%s) = NULL [ANGLE]", name);
        return result;
    }

    // Legacy path
    auto it = hostProcOverrides.find(name);
    if (it != hostProcOverrides.end())
        return it->second;
    void *result = hostProcAddrFn(name);
#ifdef __APPLE__
    if (!result)
        result = macOSGetGLSymbol(name);
    if (!result) {
        const char* coreName = mapGLESExtToCore(name);
        if (coreName) {
            auto oit = hostProcOverrides.find(coreName);
            if (oit != hostProcOverrides.end()) {
                result = oit->second;
            } else {
                result = hostProcAddrFn(coreName);
                if (!result)
                    result = macOSGetGLSymbol(coreName);
            }
        }
    }
#endif
    if (!result)
        Log::warn("FakeEGL", "eglGetProcAddress(%s) = NULL", name);
    return result;
}

}

void FakeEGL::setPreSwapCallback(std::function<void()> cb) {
    fake_egl::g_preSwapCallback = std::move(cb);
}

void FakeEGL::setProcAddrFunction(void *(*fn)(const char *)) {
    fake_egl::hostProcAddrFn = fn;
}

void FakeEGL::installLibrary() {
    if (!angle_backend::enabled) {
        // Legacy path: set up host GL overrides
        fake_egl::s_hostGlGetString = (const unsigned char* (*)(unsigned int))
            fake_egl::hostProcAddrFn("glGetString");
        fake_egl::s_hostGlGetStringi = (const unsigned char* (*)(unsigned int, unsigned int))
            fake_egl::hostProcAddrFn("glGetStringi");
        fake_egl::s_hostGlGetIntegerv = (void (*)(unsigned int, int*))
            fake_egl::hostProcAddrFn("glGetIntegerv");
#ifdef __APPLE__
        if (!fake_egl::s_hostGlGetString)
            fake_egl::s_hostGlGetString = (const unsigned char* (*)(unsigned int))
                macOSGetGLSymbol("glGetString");
        if (!fake_egl::s_hostGlGetStringi)
            fake_egl::s_hostGlGetStringi = (const unsigned char* (*)(unsigned int, unsigned int))
                macOSGetGLSymbol("glGetStringi");
        if (!fake_egl::s_hostGlGetIntegerv)
            fake_egl::s_hostGlGetIntegerv = (void (*)(unsigned int, int*))
                macOSGetGLSymbol("glGetIntegerv");
#endif
        fake_egl::hostProcOverrides["glGetString"] = (void*) +[](unsigned int name) -> const unsigned char* {
            const unsigned char* result;
            switch (name) {
                case 0x1F02:
                    result = (const unsigned char*)"OpenGL ES 3.0";
                    break;
                case 0x8B8C:
                    result = (const unsigned char*)"OpenGL ES GLSL ES 3.00";
                    break;
                case 0x1F03: {
                    if (fake_egl::s_cachedExtensions.empty()) {
                        fake_egl::s_cachedExtensions =
                            "GL_OES_vertex_array_object "
                            "GL_OES_depth_texture "
                            "GL_OES_packed_depth_stencil "
                            "GL_OES_rgb8_rgba8 "
                            "GL_OES_texture_3D "
                            "GL_OES_texture_npot "
                            "GL_OES_texture_float "
                            "GL_OES_texture_float_linear "
                            "GL_OES_texture_half_float "
                            "GL_OES_texture_half_float_linear "
                            "GL_OES_element_index_uint "
                            "GL_OES_mapbuffer "
                            "GL_OES_standard_derivatives "
                            "GL_OES_depth24 "
                            "GL_OES_fbo_render_mipmap "
                            "GL_EXT_texture_format_BGRA8888 "
                            "GL_EXT_read_format_bgra "
                            "GL_EXT_texture_compression_s3tc "
                            "GL_EXT_texture_compression_dxt1 "
                            "GL_EXT_texture_filter_anisotropic "
                            "GL_EXT_color_buffer_half_float "
                            "GL_EXT_color_buffer_float "
                            "GL_EXT_disjoint_timer_query "
                            "GL_EXT_draw_buffers "
                            "GL_EXT_instanced_arrays "
                            "GL_EXT_map_buffer_range "
                            "GL_EXT_blend_minmax "
                            "GL_EXT_sRGB "
                            "GL_EXT_shader_texture_lod "
                            "GL_EXT_texture_rg "
                            "GL_EXT_texture_storage "
                            "GL_EXT_shadow_samplers "
                            "GL_EXT_occlusion_query_boolean "
                            "GL_EXT_draw_elements_base_vertex "
                            "GL_NV_draw_buffers "
                            "GL_ANGLE_instanced_arrays "
                            "GL_ANGLE_depth_texture "
                            "GL_ANGLE_framebuffer_blit";
                        if (fake_egl::s_hostGlGetStringi && fake_egl::s_hostGlGetIntegerv) {
                            int numExt = 0;
                            fake_egl::s_hostGlGetIntegerv(0x821D, &numExt);
                            for (int i = 0; i < numExt; i++) {
                                const unsigned char* ext = fake_egl::s_hostGlGetStringi(0x1F03, i);
                                if (ext) {
                                    fake_egl::s_cachedExtensions += ' ';
                                    fake_egl::s_cachedExtensions += (const char*)ext;
                                }
                            }
                        }
                    }
                    result = (const unsigned char*)fake_egl::s_cachedExtensions.c_str();
                    break;
                }
                default:
                    result = fake_egl::s_hostGlGetString ? fake_egl::s_hostGlGetString(name)
                                                         : (const unsigned char*)"";
                    break;
            }
            return result;
        };

        fake_egl::hostProcOverrides["glGetIntegerv"] = (void*) +[](unsigned int pname, int* params) {
            if (!params) return;
            *params = 0;
            switch (pname) {
                case 0x821B: *params = 3; break;
                case 0x821C: *params = 0; break;
                case 0x8FBB: *params = 0; break;
                case 0x82D9: *params = 32; break;
                case 0x9125: *params = 64; break;
                case 0x9126: *params = 128; break;
                case 0x8E5A: *params = 64; break;
                default:
                    if (fake_egl::s_hostGlGetIntegerv)
                        fake_egl::s_hostGlGetIntegerv(pname, params);
                    break;
            }
        };

        auto hostGetError = (unsigned int (*)())fake_egl::hostProcAddrFn("glGetError");
#ifdef __APPLE__
        if (!hostGetError)
            hostGetError = (unsigned int (*)())macOSGetGLSymbol("glGetError");
#endif
        if (hostGetError) {
            static auto s_hostGetError = hostGetError;
            fake_egl::hostProcOverrides["glGetError"] = (void*) +[]() -> unsigned int {
                unsigned int err = s_hostGetError();
                return 0;
            };
        }

        {
            auto hostBindVAO = (void (*)(unsigned int))fake_egl::hostProcAddrFn("glBindVertexArray");
#ifdef __APPLE__
            if (!hostBindVAO)
                hostBindVAO = (void (*)(unsigned int))macOSGetGLSymbol("glBindVertexArray");
#endif
            if (hostBindVAO) {
                static auto s_hostBindVAO = hostBindVAO;
                fake_egl::hostProcOverrides["glBindVertexArray"] = (void*) +[](unsigned int vao) {
                    if (vao == 0) return;
                    s_hostBindVAO(vao);
                };
            }
        }
    }

    // Register EGL symbols with the linker
    std::unordered_map<std::string, void*> syms;
    syms["eglInitialize"] = (void *) fake_egl::eglInitialize;
    syms["eglTerminate"] = (void *) fake_egl::eglTerminate;
    syms["eglGetError"] = (void *) fake_egl::eglGetError;
    syms["eglQueryString"] = (void *) fake_egl::eglQueryString;
    syms["eglGetDisplay"] = (void *) fake_egl::eglGetDisplay;
    syms["eglGetCurrentDisplay"] = (void *) fake_egl::eglGetCurrentDisplay;
    syms["eglGetCurrentContext"] = (void *) fake_egl::eglGetCurrentContext;
    syms["eglChooseConfig"] = (void *) fake_egl::eglChooseConfig;
    syms["eglGetConfigAttrib"] = (void *) fake_egl::eglGetConfigAttrib;
    syms["eglCreateWindowSurface"] = (void *) fake_egl::eglCreateWindowSurface;
    syms["eglCreatePbufferSurface"] = (void *) fake_egl::eglCreatePbufferSurface;
    syms["eglDestroySurface"] = (void *) fake_egl::eglDestroySurface;
    syms["eglCreateContext"] = (void *) fake_egl::eglCreateContext;
    syms["eglDestroyContext"] = (void *) fake_egl::eglDestroyContext;
    syms["eglMakeCurrent"] = (void *) fake_egl::eglMakeCurrent;
    syms["eglSwapBuffers"] = (void *) fake_egl::eglSwapBuffers;
    syms["eglSwapInterval"] = (void *) fake_egl::eglSwapInterval;
    syms["eglQuerySurface"] = (void *) fake_egl::eglQuerySurface;
    syms["eglGetProcAddress"] = (void *) fake_egl::eglGetProcAddress;
    syms["eglBindAPI"] = (void *) fake_egl::eglBindAPI;
    syms["eglSurfaceAttrib"] = (void *) fake_egl::eglSurfaceAttrib;
    syms["eglGetConfigs"] = (void *) fake_egl::eglGetConfigs;
    syms["eglGetCurrentSurface"] = (void *) fake_egl::eglGetCurrentSurface;
    syms["eglWaitClient"] = (void *) fake_egl::eglWaitClient;
    syms["eglWaitGL"] = (void *) fake_egl::eglWaitGL;
    syms["eglWaitNative"] = (void *) fake_egl::eglWaitNative;
    syms["eglReleaseThread"] = (void *) fake_egl::eglReleaseThread;
    linker::load_library("libEGL.so", syms);
}

void FakeEGL::setupGLOverrides() {
    if (angle_backend::enabled) {
        // With ANGLE, only provide stubs for Android-specific EGL extensions
        fake_egl::hostProcOverrides["eglPresentationTimeANDROID"] = (void *) +[](EGLDisplay display, EGLSurface surface, long long time) -> EGLBoolean {
            return EGL_TRUE;
        };
        fake_egl::hostProcOverrides["eglDupNativeFenceFDANDROID"] = (void *) +[](EGLDisplay display, void *sync) -> int {
            return -1;
        };
        fprintf(stderr, "[ANGLE] GL overrides: minimal (ANGLE provides native GLES)\n");
        return;
    }

    // Legacy path
    fake_egl::hostProcOverrides["glInvalidateFramebuffer"] = (void *) +[]() {};
    fake_egl::hostProcOverrides["eglPresentationTimeANDROID"] = (void *) +[](EGLDisplay display, EGLSurface surface, long long time) -> EGLBoolean {
        return EGL_TRUE;
    };
    fake_egl::hostProcOverrides["eglCreateSyncKHR"] = (void *) +[](EGLDisplay display, unsigned int type, const int *attribs) -> void* {
        return (void*)1;
    };
    fake_egl::hostProcOverrides["eglDestroySyncKHR"] = (void *) +[](EGLDisplay display, void *sync) -> EGLBoolean {
        return EGL_TRUE;
    };
    fake_egl::hostProcOverrides["eglClientWaitSyncKHR"] = (void *) +[](EGLDisplay display, void *sync, int flags, long long timeout) -> int {
        return 0x3002;
    };
    fake_egl::hostProcOverrides["eglGetSyncAttribKHR"] = (void *) +[](EGLDisplay display, void *sync, int attribute, int *value) -> EGLBoolean {
        return EGL_TRUE;
    };
    fake_egl::hostProcOverrides["eglDupNativeFenceFDANDROID"] = (void *) +[](EGLDisplay display, void *sync) -> int {
        return -1;
    };
    fake_egl::hostProcOverrides["glCopyImageSubData"] = (void *) +[](unsigned int, unsigned int, int, int, int, int, unsigned int, unsigned int, int, int, int, int, int, int, int) {};
    fake_egl::hostProcOverrides["glCopyImageSubDataEXT"] = fake_egl::hostProcOverrides["glCopyImageSubData"];
    fake_egl::hostProcOverrides["glDebugMessageControl"] = (void *) +[](unsigned int, unsigned int, unsigned int, int, const unsigned int*, unsigned char) {};
    fake_egl::hostProcOverrides["glDebugMessageControlKHR"] = fake_egl::hostProcOverrides["glDebugMessageControl"];
    fake_egl::hostProcOverrides["glDebugMessageInsert"] = (void *) +[](unsigned int, unsigned int, unsigned int, unsigned int, int, const char*) {};
    fake_egl::hostProcOverrides["glDebugMessageInsertKHR"] = fake_egl::hostProcOverrides["glDebugMessageInsert"];
    fake_egl::hostProcOverrides["glDebugMessageCallback"] = (void *) +[](void*, const void*) {};
    fake_egl::hostProcOverrides["glDebugMessageCallbackKHR"] = fake_egl::hostProcOverrides["glDebugMessageCallback"];
    fake_egl::hostProcOverrides["glGetDebugMessageLog"] = (void *) +[](unsigned int, int, unsigned int*, unsigned int*, unsigned int*, unsigned int*, int*, char*) -> unsigned int { return 0; };
    fake_egl::hostProcOverrides["glGetDebugMessageLogKHR"] = fake_egl::hostProcOverrides["glGetDebugMessageLog"];
    fake_egl::hostProcOverrides["glObjectLabel"] = (void *) +[](unsigned int, unsigned int, int, const char*) {};
    fake_egl::hostProcOverrides["glObjectLabelEXT"] = fake_egl::hostProcOverrides["glObjectLabel"];
    fake_egl::hostProcOverrides["glInsertEventMarker"] = (void *) +[](int, const char*) {};
    fake_egl::hostProcOverrides["glPushGroupMarker"] = (void *) +[](int, const char*) {};
    fake_egl::hostProcOverrides["glPopGroupMarker"] = (void *) +[]() {};
    fake_egl::hostProcOverrides["glDispatchCompute"] = (void *) +[](unsigned int, unsigned int, unsigned int) {};
    fake_egl::hostProcOverrides["glDispatchComputeIndirect"] = (void *) +[](long) {};
    fake_egl::hostProcOverrides["glMemoryBarrier"] = (void *) +[](unsigned int) {};
    fake_egl::hostProcOverrides["glBindImageTexture"] = (void *) +[](unsigned int, unsigned int, int, unsigned char, int, unsigned int, unsigned int) {};
    fake_egl::hostProcOverrides["glGetProgramInterfaceiv"] = (void *) +[](unsigned int, unsigned int, unsigned int, int* p) { if (p) *p = 0; };
    fake_egl::hostProcOverrides["glGetProgramResourceIndex"] = (void *) +[](unsigned int, unsigned int, const char*) -> unsigned int { return 0xFFFFFFFF; };
    fake_egl::hostProcOverrides["glGetProgramResourceiv"] = (void *) +[](unsigned int, unsigned int, unsigned int, int, const unsigned int*, int, int* l, int*) { if (l) *l = 0; };
    fake_egl::hostProcOverrides["glGetProgramResourceName"] = (void *) +[](unsigned int, unsigned int, unsigned int, int bs, int* l, char* n) { if (l) *l = 0; if (n && bs > 0) n[0] = '\0'; };
    fake_egl::hostProcOverrides["glGetProgramResourceLocation"] = (void *) +[](unsigned int, unsigned int, const char*) -> int { return -1; };
    fake_egl::hostProcOverrides["glGetProgramResourceLocationIndex"] = (void *) +[](unsigned int, unsigned int, const char*) -> int { return -1; };
    fake_egl::hostProcOverrides["glDrawArraysIndirect"] = (void *) +[](unsigned int, const void*) {};
    fake_egl::hostProcOverrides["glDrawElementsIndirect"] = (void *) +[](unsigned int, unsigned int, const void*) {};
    fake_egl::hostProcOverrides["glMultiDrawArraysIndirect"] = (void *) +[](unsigned int, const void*, int, int) {};
    fake_egl::hostProcOverrides["glMultiDrawElementsIndirect"] = (void *) +[](unsigned int, unsigned int, const void*, int, int) {};
    fake_egl::hostProcOverrides["glClipControl"] = (void *) +[](unsigned int, unsigned int) {};
    fake_egl::hostProcOverrides["glGetInternalformati64v"] = (void *) +[](unsigned int, unsigned int, unsigned int, int c, long long* p) { if (p && c > 0) p[0] = 0; };
    fake_egl::hostProcOverrides["glStringMarkerGREMEDY"] = (void *) +[](int, const void*) {};
    fake_egl::hostProcOverrides["glFrameTerminatorGREMEDY"] = (void *) +[]() {};
    fake_egl::hostProcOverrides["glGetTranslatedShaderSourceANGLE"] = (void *) +[](unsigned int, int bs, int* l, char* s) { if (l) *l = 0; if (s && bs > 0) s[0] = '\0'; };

    GLCorePatch::installGL(fake_egl::hostProcOverrides, fake_egl::eglGetProcAddress);
}

bool FakeEGL::initAngle(const char* anglePath) {
    return angle_backend::init(anglePath);
}

void FakeEGL::prepareWindowForAngle(void* nsWindow) {
#ifdef __APPLE__
    if (angle_backend::enabled) {
        prepareMetalLayerForWindow(nsWindow);
        // Pre-create the ANGLE window surface on main thread.
        // This avoids a deadlock: the render thread would call eglCreateWindowSurface
        // which internally dispatches to main, but main is in the FakeLooper poll loop.
        if (g_cachedMetalLayer) {
            angle_backend::preCreateWindowSurface(g_cachedMetalLayer);
        }
    }
#endif
}
