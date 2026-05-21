#include <log.h>
#include <dlfcn.h>
#include <array>
#include <utility>
#ifdef __APPLE__
#include <pthread.h>
#endif
#include <game_window_manager.h>
#include <argparser.h>
#include <mcpelauncher/minecraft_utils.h>
#include <mcpelauncher/minecraft_version.h>
#include <mcpelauncher/crash_handler.h>
#include <mcpelauncher/path_helper.h>
#include <mcpelauncher/mod_loader.h>
#include "window_callbacks.h"
#include "splitscreen_patch.h"
#include "gl_core_patch.h"
#include "xbox_live_helper.h"
#include "shader_error_patch.h"
#include "hbui_patch.h"
#include "jni/jni_support.h"
#ifdef USE_ARMHF_SUPPORT
#include "armhf_support.h"
#endif
#if defined(__i386__) || defined(__x86_64__)
#include "cpuid.h"
#include "texel_aa_patch.h"
#include "xbox_shutdown_patch.h"
#endif
#include <build_info.h>
#include <mcpelauncher/patch_utils.h>
#include <libc_shim.h>
#include <exception>
#include <cxxabi.h>
#include <execinfo.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <mcpelauncher/linker.h>
#include <minecraft/imported/android_symbols.h>
#include "main.h"
#include "fake_looper.h"
#include "fake_assetmanager.h"
#include "fake_configuration.h"
#include "fake_egl.h"
#include "symbols.h"
#include "core_patches.h"
#include "thread_mover.h"
#if defined(__APPLE__) && defined(__aarch64__)
#include "linux_syscall_handler.h"
#endif
#include "game_activity.h"

static size_t base;
LauncherOptions options;

// Named android stub infrastructure
static std::vector<const char*> stubNames;
template<size_t N> static void androidStub() {
    Log::warn("Main", "Android stub called: %s", N < stubNames.size() ? stubNames[N] : "?");
}
template<size_t... Is>
static constexpr auto makeStubArray(std::index_sequence<Is...>) {
    return std::array<void(*)(), sizeof...(Is)>{androidStub<Is>...};
}
static auto stubFns = makeStubArray(std::make_index_sequence<128>{});

void printVersionInfo();

int main(int argc, char *argv[]) {
    std::set_terminate([]() {
        const char msg1[] = "*** std::terminate called!\n";
        write(STDERR_FILENO, msg1, sizeof(msg1) - 1);
        auto eptr = std::current_exception();
        if (eptr) {
            try { std::rethrow_exception(eptr); }
            catch (const std::exception& e) {
                fprintf(stderr, "*** Exception: %s\n", e.what());
                fflush(stderr);
            }
            catch (...) {
                const char msg2[] = "*** Unknown exception type\n";
                write(STDERR_FILENO, msg2, sizeof(msg2) - 1);
            }
        } else {
            const char msg3[] = "*** No active exception (noexcept violation or direct terminate call)\n";
            write(STDERR_FILENO, msg3, sizeof(msg3) - 1);
        }
        // Print backtrace
        void* bt[64];
        int n = backtrace(bt, 64);
        backtrace_symbols_fd(bt, n, STDERR_FILENO);
        abort();
    });
    auto windowManager = GameWindowManager::getManager();
    CrashHandler::registerCrashHandler();
    MinecraftUtils::workaroundLocaleBug();

    argparser::arg_parser p;
    argparser::arg<bool> printVersion (p, "--version", "-v", "Prints version info");
    argparser::arg<std::string> gameDir (p, "--game-dir", "-dg", "Directory with the game and assets");
    argparser::arg<std::string> dataDir (p, "--data-dir", "-dd", "Directory to use for the data");
    argparser::arg<std::string> cacheDir (p, "--cache-dir", "-dc", "Directory to use for cache");
    argparser::arg<int> windowWidth (p, "--width", "-ww", "Window width", 720);
    argparser::arg<int> windowHeight (p, "--height", "-wh", "Window height", 480);
    argparser::arg<bool> disableFmod (p, "--disable-fmod", "-df", "Disables usage of the FMod audio library");
    if (!p.parse(argc, (const char**) argv))
        return 1;
    if (printVersion) {
        printVersionInfo();
        return 0;
    }
    options.windowWidth = windowWidth;
    options.windowHeight = windowHeight;

#if defined(__aarch64__) && defined(__APPLE__)
    // Try ANGLE (Metal-backed GLES) first on macOS
    {
        std::vector<std::string> anglePaths;

        // 1. Next to the binary: <exe_dir>/angle/
        char pathBuf[1024];
        uint32_t pathSize = sizeof(pathBuf);
        if (_NSGetExecutablePath(pathBuf, &pathSize) == 0) {
            std::string exePath(pathBuf);
            anglePaths.push_back(exePath.substr(0, exePath.rfind('/')) + "/angle");
        }

        // 2. ANGLE_PATH environment variable (set by launcher UI or build scripts)
        if (const char* envPath = getenv("ANGLE_PATH")) {
            anglePaths.push_back(envPath);
        }

        // 3. ~/Library/Application Support/MacRock/bin/angle/
        if (const char* home = getenv("HOME")) {
            anglePaths.push_back(std::string(home) + "/Library/Application Support/MacRock/bin/angle");
        }

        bool angleReady = false;
        for (const auto& path : anglePaths) {
            if (FakeEGL::initAngle(path.c_str())) {
                Log::info("Launcher", "ANGLE initialized (Metal backend) from: %s", path.c_str());
                options.graphicsApi = GraphicsApi::OPENGL_ES2_ANGLE;
                angleReady = true;
                break;
            }
        }
        if (!angleReady) {
            Log::warn("Launcher", "ANGLE init failed from all paths, falling back to legacy OpenGL");
            options.graphicsApi = GraphicsApi::OPENGL;
        }
    }
#else
    options.graphicsApi = GLCorePatch::mustUseDesktopGL() ? GraphicsApi::OPENGL : GraphicsApi::OPENGL_ES2;
#endif

    if (!gameDir.get().empty())
        PathHelper::setGameDir(gameDir);
    if (!dataDir.get().empty())
        PathHelper::setDataDir(dataDir);
    if (!cacheDir.get().empty())
        PathHelper::setCacheDir(cacheDir);

    Log::info("Launcher", "Version: client %s / manifest %s", CLIENT_GIT_COMMIT_HASH, MANIFEST_GIT_COMMIT_HASH);
#if defined(__i386__) || defined(__x86_64__)
    {
        CpuId cpuid;
        Log::info("Launcher", "CPU: %s %s", cpuid.getManufacturer(), cpuid.getBrandString());
        Log::info("Launcher", "CPU supports SSSE3: %s",
                cpuid.queryFeatureFlag(CpuId::FeatureFlag::SSSE3) ? "YES" : "NO");
    }
#endif

    Log::trace("Launcher", "Loading hybris libraries");
    linker::init();
#if defined(__aarch64__) && defined(__APPLE__)
    shim::setup_bionic_tls();
    installLinuxSyscallHandler();
#endif
    auto libC = MinecraftUtils::getLibCSymbols();
    ThreadMover::hookLibC(libC);
    // Hook abort() to get a backtrace when Android code calls terminate/abort
    libC["abort"] = (void*)+[]() {
        fprintf(stderr, "*** ABORT called from Android code! Backtrace:\n");
        fflush(stderr);
        void* bt[64];
        int n = backtrace(bt, 64);
        backtrace_symbols_fd(bt, n, STDERR_FILENO);
        // Also try to get current exception info
        auto eptr = std::current_exception();
        if (eptr) {
            try { std::rethrow_exception(eptr); }
            catch (const std::exception& e) {
                fprintf(stderr, "*** Active exception: %s\n", e.what());
            }
            catch (...) {
                fprintf(stderr, "*** Active exception of unknown type\n");
            }
        }
        fflush(stderr);
        _exit(99);
    };
    linker::load_library("libc.so", libC);
    MinecraftUtils::loadLibM();
    MinecraftUtils::setupHybris();
    if (!disableFmod)
        MinecraftUtils::loadFMod();
    if (options.graphicsApi != GraphicsApi::OPENGL_ES2_ANGLE) {
        FakeEGL::setProcAddrFunction((void *(*)(const char*)) windowManager->getProcAddrFunc());
    } else {
        // ANGLE mode: set a dummy proc addr function (ANGLE handles GL resolution)
        FakeEGL::setProcAddrFunction(+[](const char* name) -> void* { return nullptr; });
    }
    FakeEGL::installLibrary();
    MinecraftUtils::setupGLES2Symbols(fake_egl::eglGetProcAddress);

    std::unordered_map<std::string, void*> android_syms;
    FakeAssetManager::initHybrisHooks(android_syms);
    FakeInputQueue::initHybrisHooks(android_syms);
    FakeLooper::initHybrisHooks(android_syms);
    FakeConfiguration::initHybrisHooks(android_syms);

    // ANativeWindow implementations - the ANativeWindow* is actually a GameWindow*
    android_syms["ANativeWindow_getWidth"] = (void *) +[](ANativeWindow *window) -> int32_t {
        int w, h;
        ((GameWindow *) window)->getWindowSize(w, h);
        Log::info("Main", "ANativeWindow_getWidth(%p) => %d", (void*)window, w);
        return w;
    };
    android_syms["ANativeWindow_getHeight"] = (void *) +[](ANativeWindow *window) -> int32_t {
        int w, h;
        ((GameWindow *) window)->getWindowSize(w, h);
        Log::info("Main", "ANativeWindow_getHeight(%p) => %d", (void*)window, h);
        return h;
    };
    android_syms["ANativeWindow_getFormat"] = (void *) +[](ANativeWindow *window) -> int32_t {
        Log::info("Main", "ANativeWindow_getFormat(%p)", (void*)window);
        return 1; // WINDOW_FORMAT_RGBA_8888
    };
    android_syms["ANativeWindow_setBuffersGeometry"] = (void *) +[](ANativeWindow *window, int32_t width, int32_t height, int32_t format) -> int32_t {
        return 0; // success
    };
    android_syms["ANativeWindow_acquire"] = (void *) +[](ANativeWindow *window) {};
    android_syms["ANativeWindow_release"] = (void *) +[](ANativeWindow *window) {};
    android_syms["ANativeWindow_lock"] = (void *) +[](ANativeWindow *window, void *outBuffer, void *inOutDirtyBounds) -> int32_t {
        return -1; // not supported
    };
    android_syms["ANativeWindow_unlockAndPost"] = (void *) +[](ANativeWindow *window) -> int32_t {
        return -1; // not supported
    };
    android_syms["ANativeWindow_setBuffersTransform"] = (void *) +[](ANativeWindow *window, int32_t transform) -> int32_t {
        return 0;
    };
    android_syms["ANativeWindow_setFrameRate"] = (void *) +[](ANativeWindow *window, float frameRate, int8_t compatibility, int8_t changeFrameRateStrategy) -> int32_t {
        Log::info("Main", "ANativeWindow_setFrameRate(%p, %.1f, %d, %d)", (void*)window, frameRate, (int)compatibility, (int)changeFrameRateStrategy);
        return 0; // success
    };

    // ANativeWindow_fromSurface - critical for rendering!
    // The game calls this to get an ANativeWindow* from a Java Surface object.
    // We return our GameWindow pointer.
    android_syms["ANativeWindow_fromSurface"] = (void *) +[](JNIEnv *env, jobject surface) -> ANativeWindow* {
        ANativeWindow* w = FakeLooper::getGlobalWindow();
        Log::info("Main", "ANativeWindow_fromSurface(surface=%p) => %p", (void*)surface, (void*)w);
        return w;
    };

    // AHardwareBuffer stubs
    android_syms["AHardwareBuffer_allocate"] = (void *) +[](void *desc, void **outBuffer) -> int {
        return -1; // not supported
    };
    android_syms["AHardwareBuffer_release"] = (void *) +[](void *buffer) {};
    android_syms["AHardwareBuffer_lock"] = (void *) +[](void *buffer, uint64_t usage, int32_t fence, void *rect, void **outAddr) -> int {
        return -1;
    };
    android_syms["AHardwareBuffer_unlock"] = (void *) +[](void *buffer, int32_t *fence) -> int {
        return -1;
    };
    android_syms["AHardwareBuffer_describe"] = (void *) +[](void *buffer, void *outDesc) {};
    android_syms["AHardwareBuffer_acquire"] = (void *) +[](void *buffer) {};

    // AChoreographer implementation - fires VSync callbacks via FakeLooper
    android_syms["AChoreographer_getInstance"] = (void *) +[]() -> void* {
        return (void*)1; // return non-null fake handle
    };
    using ChoreographerCallback = void (*)(long, void*);
    android_syms["AChoreographer_postFrameCallback"] = (void *) +[](void *choreographer, ChoreographerCallback callback, void *data) {
        Log::info("Choreographer", "postFrameCallback(cb=%p, data=%p)", (void*)callback, data);
        auto* looper = FakeLooper::getGlobalLooper();
        if (looper && callback) {
            auto cb = callback;
            auto d = data;
            looper->postCallback([cb, d]() {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                long frameTimeNanos = ts.tv_sec * 1000000000L + ts.tv_nsec;
                cb(frameTimeNanos, d);
            });
        }
    };
    android_syms["AChoreographer_postFrameCallbackDelayed"] = (void *) +[](void *choreographer, ChoreographerCallback callback, long delayMillis, void *data) {
        Log::info("Choreographer", "postFrameCallbackDelayed(cb=%p, delay=%ld, data=%p)", (void*)callback, delayMillis, data);
        auto* looper = FakeLooper::getGlobalLooper();
        if (looper && callback) {
            auto cb = callback;
            auto d = data;
            looper->postCallback([cb, d]() {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                long frameTimeNanos = ts.tv_sec * 1000000000L + ts.tv_nsec;
                cb(frameTimeNanos, d);
            });
        }
    };

    // MC 1.26+ AChoreographer extensions (refresh rate + vsync callbacks)
    android_syms["AChoreographer_registerRefreshRateCallback"] = (void *) +[](void *choreographer, void *callback, void *data) {
        // No-op: we don't track display refresh rate changes
    };
    android_syms["AChoreographer_unregisterRefreshRateCallback"] = (void *) +[](void *choreographer, void *callback, void *data) {};
    android_syms["AChoreographer_postVsyncCallback"] = (void *) +[](void *choreographer, void *callback, void *data) {
        // Treat like postFrameCallback — post to looper
        auto* looper = FakeLooper::getGlobalLooper();
        if (looper && callback) {
            looper->postCallback([callback, data]() {
                // VsyncCallback gets a frameData struct pointer — we pass null
                // since the game falls back to frame timing without it
                ((void(*)(void*, void*))callback)(data, nullptr);
            });
        }
    };
    android_syms["AChoreographerFrameCallbackData_getPreferredFrameTimelineIndex"] = (void *) +[](void *data) -> int { return 0; };
    android_syms["AChoreographerFrameCallbackData_getFrameTimelineExpectedPresentationTimeNanos"] = (void *) +[](void *data, int idx) -> long {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return ts.tv_sec * 1000000000L + ts.tv_nsec + 16666667L; // ~60fps
    };
    android_syms["AChoreographerFrameCallbackData_getFrameTimelineDeadlineNanos"] = (void *) +[](void *data, int idx) -> long {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return ts.tv_sec * 1000000000L + ts.tv_nsec + 16666667L;
    };

    // ATrace extended stubs (MC 1.26+ uses these via dlsym)
    android_syms["ATrace_setCounter"] = (void *) +[](const char *counterName, int64_t counterValue) {};
    android_syms["ATrace_beginAsyncSection"] = (void *) +[](const char *sectionName, int32_t cookie) {};
    android_syms["ATrace_endAsyncSection"] = (void *) +[](const char *sectionName, int32_t cookie) {};

    size_t stubIdx = 0;

    for (auto s = android_symbols; *s; s++) { // stub missing symbols
        std::string name = *s;
        if (android_syms.count(name) == 0) { // only stub if not already implemented
            if (stubIdx < stubFns.size()) {
                stubNames.push_back(strdup(name.c_str()));
                android_syms.insert({name, (void *) stubFns[stubIdx++]});
                Log::info("Main", "Stubbing android symbol: %s (stub #%zu)", name.c_str(), stubIdx - 1);
            } else {
                android_syms.insert({name, (void *) +[]() {
                    Log::warn("Main", "Android stub called (overflow)");
                }});
            }
        }
    }
    linker::load_library("libandroid.so", android_syms);

#ifdef USE_ARMHF_SUPPORT
    ArmhfSupport::install();
#endif
    auto libSearchPath = PathHelper::findGameFile(std::string("lib/") + MinecraftUtils::getLibraryAbi());
    Log::info("Launcher", "Setting LD_LIBRARY_PATH to: %s", libSearchPath.c_str());
    linker::update_LD_LIBRARY_PATH(libSearchPath.data());

    Log::trace("Launcher", "Loading Minecraft library");
    static void* handle = MinecraftUtils::loadMinecraftLib();
    Log::info("Launcher", "Loaded Minecraft library");
    Log::debug("Launcher", "Minecraft is at offset 0x%p", (void *) MinecraftUtils::getLibraryBase(handle));
    base = MinecraftUtils::getLibraryBase(handle);

#if defined(__aarch64__) && defined(__APPLE__)
    // Patch SVC #0 instructions in the loaded game binary.
    // The game's ARM64 code contains Linux SVC #0 syscalls that must be
    // redirected through our handler before the code executes.
    patchSVCInstructions(handle);
#endif

    ModLoader modLoader;
    modLoader.loadModsFromDirectory(PathHelper::getPrimaryDataDirectory() + "mods/");

    Log::info("Launcher", "Game version: %s", MinecraftVersion::getString().c_str());

    Log::info("Launcher", "Applying patches");
    SymbolsHelper::initSymbols(handle);
    CorePatches::install(handle);
#ifdef __i386__
//    XboxShutdownPatch::install(handle);
    TexelAAPatch::install(handle);
    HbuiPatch::install(handle);
    SplitscreenPatch::install(handle);
    ShaderErrorPatch::install(handle);
#endif
    if (options.graphicsApi == GraphicsApi::OPENGL)
        GLCorePatch::install(handle);

    Log::info("Launcher", "Initializing JNI");
    JniSupport support;
    FakeLooper::setJniSupport(&support);
    support.registerMinecraftNatives(+[](const char *sym) {
        return linker::dlsym(handle, sym);
    });

    // Detect GameActivity vs NativeActivity
    auto gameActivityOnCreate = (GameActivity_createFunc *) linker::dlsym(handle, "GameActivity_onCreate");
    auto nativeActivityOnCreate = (ANativeActivity_createFunc *) linker::dlsym(handle, "ANativeActivity_onCreate");

    if (gameActivityOnCreate) {
        Log::info("Launcher", "Using GameActivity API (Minecraft 1.20+)");
        ThreadMover::arm();
        std::thread startThread([&support, gameActivityOnCreate]() {
            support.startGameActivity(gameActivityOnCreate);
        });
        startThread.detach();
    } else if (nativeActivityOnCreate) {
        Log::info("Launcher", "Using NativeActivity API");
        ThreadMover::arm();
        std::thread startThread([&support, nativeActivityOnCreate]() {
            support.startGame(nativeActivityOnCreate);
        });
        startThread.detach();
    } else {
        Log::error("Launcher", "Neither GameActivity_onCreate nor ANativeActivity_onCreate found!");
        return 1;
    }

    Log::info("Launcher", "Executing main thread (game's android_main)");
    ThreadMover::executeMainThread();
    Log::info("Launcher", "Game's android_main returned! Game thread has exited.");
    support.setLooperRunning(false);

//    XboxLivePatches::workaroundShutdownFreeze(handle);
#ifdef __i386__
    XboxShutdownPatch::notifyShutdown();
#endif

    XboxLiveHelper::getInstance().shutdown();
    return 0;
}

void printVersionInfo() {
    printf("mcpelauncher-client %s / manifest %s\n", CLIENT_GIT_COMMIT_HASH, MANIFEST_GIT_COMMIT_HASH);
#if defined(__i386__) || defined(__x86_64__)
    CpuId cpuid;
    printf("CPU: %s %s\n", cpuid.getManufacturer(), cpuid.getBrandString());
    printf("SSSE3 support: %s\n", cpuid.queryFeatureFlag(CpuId::FeatureFlag::SSSE3) ? "YES" : "NO");
#endif
    auto windowManager = GameWindowManager::getManager();
    GraphicsApi graphicsApi = GLCorePatch::mustUseDesktopGL() ? GraphicsApi::OPENGL : GraphicsApi::OPENGL_ES2;
    auto window = windowManager->createWindow("mcpelauncher", 32, 32, graphicsApi);
    auto glGetString = (const char* (*)(int)) windowManager->getProcAddrFunc()("glGetString");
    printf("GL Vendor: %s\n", glGetString(0x1F00 /* GL_VENDOR */));
    printf("GL Renderer: %s\n", glGetString(0x1F01 /* GL_RENDERER */));
    printf("GL Version: %s\n", glGetString(0x1F02 /* GL_VERSION */));
    printf("MSA daemon path: %s\n", XboxLiveHelper::findMsa().c_str());
}