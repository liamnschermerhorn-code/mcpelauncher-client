#include "fake_looper.h"
#include "main.h"
#include "shader_error_patch.h"
#include "splitscreen_patch.h"
#include "gl_core_patch.h"
#include "core_patches.h"
#include "fake_egl.h"
#include <libc_shim.h>
#include <sys/poll.h>
#include <unistd.h>

#include <game_window_manager.h>
#include <log.h>

// GameActivity native_app_glue command codes (different from NativeActivity!)
// GameActivity inserts SOFTWARE_KB_VIS_CHANGED at position 6, shifting all
// subsequent values by 1. Using NativeActivity values causes the game to
// misinterpret commands (e.g. START=10 becomes LOW_MEMORY).
enum {
    APP_CMD_INPUT_CHANGED = 0,       // Unused in GameActivity
    APP_CMD_INIT_WINDOW = 1,
    APP_CMD_TERM_WINDOW = 2,
    APP_CMD_WINDOW_RESIZED = 3,
    APP_CMD_WINDOW_REDRAW_NEEDED = 4,
    APP_CMD_CONTENT_RECT_CHANGED = 5,
    APP_CMD_SOFTWARE_KB_VIS_CHANGED = 6, // GameActivity-specific (not in NativeActivity)
    APP_CMD_GAINED_FOCUS = 7,         // Was 6 in NativeActivity
    APP_CMD_LOST_FOCUS = 8,
    APP_CMD_CONFIG_CHANGED = 9,
    APP_CMD_LOW_MEMORY = 10,
    APP_CMD_START = 11,               // Was 10 in NativeActivity
    APP_CMD_RESUME = 12,              // Was 11 in NativeActivity
    APP_CMD_SAVE_STATE = 13,
    APP_CMD_PAUSE = 14,
    APP_CMD_STOP = 15,
    APP_CMD_DESTROY = 16,             // Was 15 in NativeActivity
};

JniSupport *FakeLooper::jniSupport;
thread_local std::unique_ptr<FakeLooper> FakeLooper::currentLooper;
std::atomic<FakeLooper*> FakeLooper::globalLooper{nullptr};

void FakeLooper::initHybrisHooks(std::unordered_map<std::string, void*> &syms) {
    syms["ALooper_prepare"] = (void *) +[]() {
        if (currentLooper)
            throw std::runtime_error("Looper already prepared");
        currentLooper = std::make_unique<FakeLooper>();
        // Only the first looper (main game thread) creates the window
        FakeLooper* expected = nullptr;
        if (globalLooper.compare_exchange_strong(expected, currentLooper.get())) {
            currentLooper->prepare();
        }
        return (ALooper *) (void *) currentLooper.get();
    };
    syms["ALooper_addFd"] = (void *) +[](ALooper *looper, int fd, int ident, int events, ALooper_callbackFunc callback, void *data) {
        return ((FakeLooper *) (void *) looper)->addFd(fd, ident, events, callback, data);
    };
    syms["ALooper_pollAll"] = (void *) +[](int timeoutMillis, int *outFd, int *outEvents, void **outData) {
        return currentLooper->pollAll(timeoutMillis, outFd, outEvents, outData);
    };
    syms["ALooper_pollOnce"] = (void *) +[](int timeoutMillis, int *outFd, int *outEvents, void **outData) {
        return currentLooper->pollAll(timeoutMillis, outFd, outEvents, outData);
    };
    syms["AInputQueue_attachLooper"] = (void *) +[](AInputQueue *queue, ALooper *looper, int ident, ALooper_callbackFunc callback, void *data) {
        ((FakeLooper *) (void *) looper)->attachInputQueue(ident, callback, data);
    };

    syms["ANativeActivity_finish"] = (void *) +[](ANativeActivity *native) {
        FakeJni::JniEnvContext ctx (*(FakeJni::Jvm *) native->vm);
        auto activity = std::dynamic_pointer_cast<MainActivity>(ctx.getJniEnv().resolveReference(native->clazz));
        activity->quitCallback();
    };
}

void FakeLooper::prepare() {
    jniSupport->setLooperRunning(true);

    Log::info("Launcher", "Loading gamepad mappings");
    WindowCallbacks::loadGamepadMappings();

    Log::info("Launcher", "Creating window (api=%d, %dx%d)",
              (int)options.graphicsApi, options.windowWidth, options.windowHeight);
    associatedWindow = GameWindowManager::getManager()->createWindow("Minecraft",
            options.windowWidth, options.windowHeight, options.graphicsApi);
    Log::info("Launcher", "Window created: %p", associatedWindow.get());
    jniSupport->onWindowCreated((ANativeWindow *) (void *) associatedWindow.get(),
            (AInputQueue *) (void *) &fakeInputQueue);
    associatedWindowCallbacks = std::make_shared<WindowCallbacks>(*associatedWindow, *jniSupport, fakeInputQueue);
    associatedWindowCallbacks->registerCallbacks();

    CorePatches::setGameWindow(associatedWindow);

    associatedWindow->show();
    FakeEGL::prepareWindowForAngle(associatedWindow->getNativeWindow());
    FakeEGL::setupGLOverrides();
    SplitscreenPatch::onGLContextCreated();
    ShaderErrorPatch::onGLContextCreated();

    // Release the GL context from this thread so the render thread can claim it
    // via eglMakeCurrent. On macOS, a context can only be current on one thread.
    associatedWindow->releaseContext();

    // Register a pre-swap hook that drains queued input events and dispatches
    // them via GameActivity callbacks. The hook runs on the render thread
    // (the only thread allowed to call eglSwapBuffers), so ANGLE's TLS GL
    // state lookups succeed there — direct calls from any other thread crash
    // with a NULL deref in libGLESv2.
    FakeLooper* self = this;
    FakeEGL::setPreSwapCallback([self]() {
        self->drainInputToGameActivity();
    });
    Log::info("FakeLooper", "Registered preSwap callback for input dispatch");
}

void FakeLooper::drainInputToGameActivity() {
#if defined(__aarch64__) && defined(__APPLE__)
    // This runs on the render thread, which was created by ANGLE / macOS
    // pthread, not by our shimmed pthread_create. That means TLS_SLOT_STACK_GUARD
    // (TPIDRRO_EL0 + 0x28) wasn't initialized by setup_bionic_tls, so Bedrock's
    // __stack_chk_guard reads return stale macOS pthread data → canary mismatch
    // → __stack_chk_fail abort. Write our canary into the slot every dispatch
    // (idempotent, cheap) so the slot is correct when Bedrock's function entry
    // AND exit re-read it.
    shim::setup_bionic_tls();
#endif
    if (!jniSupport) return;
    std::vector<FakeKeyEvent> keys;
    std::vector<FakeMotionEvent> motions;
    fakeInputQueue.drain(16, keys, motions);
    if (keys.empty() && motions.empty())
        return;
    for (auto &k : keys) {
        jniSupport->onKeyEvent(k.action == AKEY_EVENT_ACTION_DOWN, k.keyCode, 0);
    }
    // Render-thread dispatch path DISABLED — dispatch happens from
    // FakeLooper::pollAll on the GAME thread instead. Bedrock's allocator
    // is thread-local; alloc must match free thread. Keep this function as
    // a no-op so the preSwap hook stays harmless.
    (void)motions;
}

FakeLooper::~FakeLooper() {
    CorePatches::setGameWindow(nullptr);
    associatedWindow.reset();
    associatedWindowCallbacks.reset();
}

int FakeLooper::addFd(int fd, int ident, int events, ALooper_callbackFunc callback, void *data) {
    Log::info("FakeLooper", "addFd(fd=%d, ident=%d, events=%d, callback=%p, data=%p)",
              fd, ident, events, (void*)callback, data);
    if (androidEvent) {
        Log::warn("FakeLooper", "addFd: androidEvent already set (fd=%d), ignoring new fd=%d", androidEvent.fd, fd);
        return -1;
    }
    if (callback != nullptr)
        throw std::runtime_error("callback is not supported");
    androidEvent = EventEntry(fd, ident, events, data);
    return 1;
}

void FakeLooper::attachInputQueue(int ident, ALooper_callbackFunc callback, void *data) {
    if (inputEntry)
        throw std::runtime_error("attachInputQueue already called on this looper");
    if (callback != nullptr)
        throw std::runtime_error("callback is not supported");
    inputEntry = EventEntry(-1, ident, 0, data);
}

int FakeLooper::pollAll(int timeoutMillis, int *outFd, int *outEvents, void **outData) {
    static int pollCount = 0;
    pollCount++;
    if (pollCount <= 10 || pollCount % 100000 == 0)
        Log::info("FakeLooper", "pollAll #%d (timeout=%d)", pollCount, timeoutMillis);

    // Helper: check all event sources (callbacks, pipe, input, window)
    auto checkEvents = [&]() -> int {
        // 1. Poll window events first (GLFW) — must happen on main thread
        //    This processes mouse/keyboard/resize into the input queue
        if (associatedWindow) {
            associatedWindow->pollEvents();
            associatedWindowCallbacks->markRequeueGamepadInput();
        }

        // 2. Drain ONE pending callback (Choreographer, posted runnables)
        {
            std::function<void()> cb;
            size_t remaining = 0;
            {
                std::lock_guard<std::mutex> lock(pendingMutex);
                if (!pendingCallbacks.empty()) {
                    cb = std::move(pendingCallbacks.front());
                    pendingCallbacks.erase(pendingCallbacks.begin());
                    remaining = pendingCallbacks.size();
                }
            }
            if (cb) {
                static int cbCount = 0;
                cbCount++;
                if (cbCount <= 30 || cbCount % 1000 == 0)
                    Log::info("FakeLooper", "Executing callback #%d (%zu remaining)", cbCount, remaining);
                cb();
                return ALOOPER_POLL_CALLBACK;
            }
        }

        // 3. Check android command pipe (non-blocking)
        if (androidEvent) {
            pollfd f;
            f.fd = androidEvent.fd;
            f.events = androidEvent.events;
            if (poll(&f, 1, 0) > 0) {
                androidEvent.fill(outFd, outData);
                if (outEvents)
                    *outEvents = f.revents;
                return androidEvent.ident;
            }
        }

        // 4. Check input queue
        if (inputEntry && fakeInputQueue.hasEvents()) {
            inputEntry.fill(outFd, outData);
            return inputEntry.ident;
        }

        // Drain pending input on the GAME thread. Bedrock has a thread-local
        // allocator: `_Znwm` and `_ZdlPv` both reference the same allocator
        // object but Bedrock buffers the event and later frees from this
        // (game) thread. Allocating from preSwap (render thread) gave the
        // wrong heap, hence "POINTER NOT ALLOCATED" abort. Dispatch from
        // here so alloc + free happen on the same thread.
        if (jniSupport) {
            std::vector<FakeKeyEvent> keys;
            std::vector<FakeMotionEvent> motions;
            fakeInputQueue.drain(16, keys, motions);
            for (auto &k : keys) {
                jniSupport->onKeyEvent(k.action == AKEY_EVENT_ACTION_DOWN,
                                       k.keyCode, 0);
            }
            for (auto &m : motions) {
                if (m.action != AMOTION_EVENT_ACTION_DOWN &&
                    m.action != AMOTION_EVENT_ACTION_UP)
                    continue;
                jniSupport->onTouchEvent(m.action, 0, m.x, m.y, m.pointerId);
            }
        }

        return -999; // no events
    };

    // First check: immediate
    int result = checkEvents();
    if (result != -999)
        return result;

    if (timeoutMillis == 0)
        return ALOOPER_POLL_TIMEOUT;

    // For blocking polls (timeout=-1 or >0), sleep briefly between checks
    // to avoid spinning. Wake every ~4ms to poll GLFW window events.
    auto deadline = std::chrono::steady_clock::now();
    if (timeoutMillis > 0) {
        deadline += std::chrono::milliseconds(timeoutMillis);
    } else {
        deadline += std::chrono::hours(1); // effectively infinite
    }

    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::unique_lock<std::mutex> lock(pendingMutex);
            pendingCV.wait_for(lock, std::chrono::milliseconds(4));
        }

        result = checkEvents();
        if (result != -999)
            return result;
    }

    return ALOOPER_POLL_TIMEOUT;
}

