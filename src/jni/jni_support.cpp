#include <log.h>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <atomic>
#include <chrono>
#include <typeinfo>
#include <unistd.h>
#include <sys/mman.h>
#include <cerrno>
#include <android/input.h>
#include <FileUtil.h>
#include <mcpelauncher/path_helper.h>
#include <mcpelauncher/linker.h>
#include "jni_support.h"
#include "xal_platform.h"
#include "xbox_live.h"
#include "cert_manager.h"
#include "package_source.h"
#include "../xbox_live_helper.h"
#include "http_stub.h"
#include "../fake_looper.h"
#include "crypto.h"
#include "xbox_httpclient.h"

static jobject jni_Class_getClassLoader(JNIEnv* env, jobject) {
    // Return the singleton ClassLoader instance
    auto loader = ClassLoader::getInstance();
    FakeJni::JniEnvContext ctx;
    return ctx.getJniEnv().createLocalReference(std::static_pointer_cast<FakeJni::JObject>(loader));
}

void JniSupport::registerJniClasses() {
    vm.registerClass<FakeJni::JArray<FakeJni::JString>>();

    vm.registerClass<File>();
    vm.registerClass<ClassLoader>();

    // Register getClassLoader on java/lang/Class (needed by Minecraft 1.20+ JNI_OnLoad)
    {
        JNINativeMethod method;
        method.name = (char*)"getClassLoader";
        method.signature = (char*)"()Ljava/lang/ClassLoader;";
        method.fnPtr = (void*)jni_Class_getClassLoader;
        FakeJni::JClass::getDescriptor()->registerMethod(new FakeJni::JMethodID(&method));
    }

    vm.registerClass<BuildVersion>();
    vm.registerClass<Context>();
    vm.registerClass<ContextWrapper>();
    vm.registerClass<HardwareInfo>();
    vm.registerClass<NotificationListenerService>();
    vm.registerClass<IBinder>();
    vm.registerClass<View>();
    vm.registerClass<Window>();
    vm.registerClass<Display>();
    vm.registerClass<WindowManager>();
    vm.registerClass<InputMethodManager>();
    vm.registerClass<Activity>();
    vm.registerClass<NativeActivity>();
    vm.registerClass<MainActivity>();

    vm.registerClass<StoreListener>();
    vm.registerClass<NativeStoreListener>();
    vm.registerClass<Store>();
    vm.registerClass<StoreFactory>();

    vm.registerClass<XboxInterop>();

    vm.registerClass<InputStream>();
    vm.registerClass<ByteArrayInputStream>();
    vm.registerClass<Certificate>();
    vm.registerClass<X509Certificate>();
    vm.registerClass<CertificateFactory>();
    vm.registerClass<TrustManager>();
    vm.registerClass<X509TrustManager>();
    vm.registerClass<TrustManagerFactory>();
    vm.registerClass<StrictHostnameVerifier>();

    vm.registerClass<PackageSource>();
    vm.registerClass<PackageSourceListener>();
    vm.registerClass<NativePackageSourceListener>();
    vm.registerClass<PackageSourceFactory>();

    vm.registerClass<Header>();
    vm.registerClass<HTTPResponse>();
    vm.registerClass<HTTPRequest>();

    vm.registerClass<Base64>();
    vm.registerClass<KeySpec>();
    vm.registerClass<X509EncodedKeySpec>();
    vm.registerClass<PublicKey>();
    vm.registerClass<KeyFactory>();
    vm.registerClass<Signature>();
    vm.registerClass<Arrays>();

    vm.registerClass<HttpClientRequest>();
    vm.registerClass<HttpClientResponse>();
    vm.registerClass<NetworkObserver>();
    vm.registerClass<HttpClientWebSocket>();
}

void JniSupport::registerMinecraftNatives(void *(*symResolver)(const char *)) {
    registerNatives(MainActivity::getDescriptor(), {
            {"nativeRegisterThis", "()V"},
            {"nativeShutdown", "()V"},
            {"nativeResize", "(II)V"},
            {"nativeSetTextboxText", "(Ljava/lang/String;)V"},
            {"nativeReturnKeyPressed", "()V"},
            {"nativeOnPickImageSuccess", "(JLjava/lang/String;)V"},
            {"nativeOnPickImageCancel", "(J)V"},
            {"nativeRunNativeCallbackOnUiThread", "(J)V"}
    }, symResolver);
    registerNatives(NativeStoreListener::getDescriptor(), {
            {"onStoreInitialized", "(JZ)V"}
    }, symResolver);
    registerNatives(JellyBeanDeviceManager::getDescriptor(), {
            {"onInputDeviceAddedNative", "(I)V"},
            {"onInputDeviceRemovedNative", "(I)V"}
    }, symResolver);
}

JniSupport::JniSupport() : textInput([this](std::string const &str) { return onSetTextboxText(str); }) {
    registerJniClasses();
    // Publish the VM so the libcurl worker thread can attach a JNIEnv when
    // firing libHttpClient.Android.so's response callbacks back into the game.
    xboxhttp::setVm(&vm);
}

void JniSupport::registerNatives(std::shared_ptr<FakeJni::JClass const> clazz,
        std::vector<JniSupport::NativeEntry> entries, void *(*symResolver)(const char *)) {
    FakeJni::LocalFrame frame (vm);

    std::string cppClassName = clazz->getName();
    std::replace(cppClassName.begin(), cppClassName.end(), '/', '_');

    std::vector<JNINativeMethod> javaEntries;
    for (auto const &ent : entries) {
        auto cppSymName = std::string("Java_") + cppClassName + "_" + ent.name;
        auto cppSym = symResolver(cppSymName.c_str());
        if (cppSym == nullptr) {
            Log::error("JniSupport", "Missing native symbol: %s", cppSymName.c_str());
            continue;
        }

        javaEntries.push_back({(char *) ent.name, (char *) ent.sig, cppSym});
    }

    auto jClazz = frame.getJniEnv().createLocalReference(std::const_pointer_cast<FakeJni::JClass>(clazz));
    if (frame.getJniEnv().RegisterNatives((jclass) jClazz, javaEntries.data(), javaEntries.size()) != JNI_OK)
        throw std::runtime_error("RegisterNatives failed");
}

// The bad_function_call originates at libminecraftpe+0x10cadae4 (a bl into
// std::function::operator() on an empty function). The containing function is
// anonymous (stripped) and starts at +0x10cadad0. Patch its first instruction
// to `ret` (0xd65f03c0) so the 3 std::function listener invocations are
// skipped. Without this, ONE of the 3 listeners is empty → terminate.
static void patchHeadphonesNoOp() {
    extern std::atomic<uint64_t> g_libminecraftpe_load_base;
    uint64_t base = g_libminecraftpe_load_base.load(std::memory_order_relaxed);
    if (!base) {
        fprintf(stderr, "[hp-patch] libminecraftpe load_base unknown\n");
        return;
    }
    // Patch each containing function's prologue to `ret` — safer than NOP'ing
    // the throw bl (which leaves the function half-done and crashes downstream).
    // The function returns early without doing its work, but doesn't throw.
    static const uintptr_t kPrologueOffsets[] = {
        0x10cadad0, // (1) headphones-related — startup crash
        0x10e4c050, // (2) post-dialog throw (called from +0x91dd9a8) —
                    //     identified via disassembly, clean function entry.
    };
    for (uintptr_t off : kPrologueOffsets) {
        uint32_t* code = (uint32_t*)(base + off);
        uint32_t original = code[0];
        uintptr_t pgsz = 16384;
        uintptr_t page = (uintptr_t)code & ~(pgsz - 1);
        if (mprotect((void*)page, pgsz, PROT_READ | PROT_WRITE) != 0) {
            fprintf(stderr, "[hp-patch] mprotect RW @ libmcp+0x%lx failed errno=%d\n",
                    off, errno);
            continue;
        }
        code[0] = 0xd65f03c0; // ret
        if (mprotect((void*)page, pgsz, PROT_READ | PROT_EXEC) != 0) {
            fprintf(stderr, "[hp-patch] mprotect RX restore @ libmcp+0x%lx failed errno=%d\n",
                    off, errno);
        }
        __builtin___clear_cache((char*)code, (char*)code + 4);
        fprintf(stderr, "[hp-patch] bad_function_call site libmcp+0x%lx: 0x%08x -> ret\n",
                off, original);
    }
}

static void patchV8RwxFlag() {
    void* h = linker::dlopen("libminecraftpe.so", 0);
    if (!h) {
        fprintf(stderr, "[v8-patch] libminecraftpe handle null, cannot patch\n");
        return;
    }
    auto* flag = (uint8_t*)linker::dlsym(
        h, "_ZN2v88internal25FLAG_write_code_using_rwxE");
    if (!flag) {
        fprintf(stderr, "[v8-patch] FLAG_write_code_using_rwx symbol not found\n");
        return;
    }
    fprintf(stderr, "[v8-patch] FLAG_write_code_using_rwx was %u @ %p, setting to 0\n",
            (unsigned)*flag, (void*)flag);
    *flag = 0;
}

// libminecraftpe ships its own libc++_shared.so with its own std::terminate
// handler that just prints "libc++abi: terminating..." and abort()s. Hook
// std::set_terminate inside THAT runtime to install our handler that prints
// the exception type, an extended message, and a frame-pointer backtrace.
extern std::atomic<uint64_t> g_libminecraftpe_load_base;
static void* g_libcxx_handle = nullptr;
static const std::type_info* (*g_cxa_current_exception_type)() = nullptr;

static void mcpelauncher_ndk_terminate() {
    const char* type_name = "<unknown>";
    if (g_cxa_current_exception_type) {
        const std::type_info* ti = g_cxa_current_exception_type();
        if (ti) type_name = ti->name();
    }
    fprintf(stderr, "\n=== [ndk-terminate] libminecraftpe libc++_shared.so terminate fired ===\n");
    fprintf(stderr, "    exception type (mangled): %s\n", type_name);
    // Stack walk via fp chain to identify throw site
    uint64_t fp = (uint64_t)__builtin_frame_address(0);
    uint64_t base = g_libminecraftpe_load_base.load(std::memory_order_relaxed);
    fprintf(stderr, "    frame-pointer chain (libminecraftpe load_base=0x%llx):\n",
            (unsigned long long)base);
    for (int frame = 0; frame < 24; frame++) {
        if (fp == 0 || (fp & 7)) break;
        uint64_t frame_data[2] = {0};
        memcpy(frame_data, (void*)fp, sizeof(frame_data));
        uint64_t lr = frame_data[1];
        uint64_t lr_off = (base && lr > base) ? (lr - base) : 0;
        fprintf(stderr, "      #%-2d lr=0x%llx%s\n",
                frame, (unsigned long long)lr,
                lr_off ? " libminecraftpe+0x" : "");
        if (lr_off) fprintf(stderr, "            offset 0x%llx\n",
                            (unsigned long long)lr_off);
        uint64_t next_fp = frame_data[0];
        if (next_fp <= fp) break;
        fp = next_fp;
    }
    fflush(stderr);
    _exit(99);
}

// Global bad_function_call suppressor: patch libc++_shared.so's __cxa_throw to
// immediately return. When std::function tries to throw, throw silently fails,
// caller continues. Compiler-inserted unreachable traps after the throw may
// fire EXC_BREAKPOINT (BRK) which our Mach handler catches and skips.
static void patchCxaThrowNoOp() {
    void* lib = linker::dlopen("libc++_shared.so", 0);
    if (!lib) {
        fprintf(stderr, "[cxa-patch] libc++_shared.so handle null\n");
        return;
    }
    void* fn = linker::dlsym(lib, "__cxa_throw");
    if (!fn) {
        fprintf(stderr, "[cxa-patch] __cxa_throw symbol not found\n");
        return;
    }
    uint32_t* code = (uint32_t*)fn;
    uint32_t original = code[0];
    uintptr_t pgsz = 16384;
    uintptr_t page = (uintptr_t)code & ~(pgsz - 1);
    if (mprotect((void*)page, pgsz, PROT_READ | PROT_WRITE) != 0) {
        fprintf(stderr, "[cxa-patch] mprotect RW failed errno=%d\n", errno);
        return;
    }
    code[0] = 0xd65f03c0; // ret
    if (mprotect((void*)page, pgsz, PROT_READ | PROT_EXEC) != 0) {
        fprintf(stderr, "[cxa-patch] mprotect RX failed errno=%d\n", errno);
    }
    __builtin___clear_cache((char*)code, (char*)code + 4);
    fprintf(stderr, "[cxa-patch] __cxa_throw @ %p: 0x%08x -> ret (global bad_function_call suppression)\n",
            fn, original);
}

static void installNdkTerminateHandler() {
    if (g_libcxx_handle) return; // already installed
    g_libcxx_handle = linker::dlopen("libc++_shared.so", 0);
    if (!g_libcxx_handle) {
        fprintf(stderr, "[ndk-terminate] libc++_shared.so handle null, cannot install\n");
        return;
    }
    // std::set_terminate(void(*)()) -> previous handler. Mangled standard sig.
    using set_terminate_fn = void (*)(void(*)());
    auto setterm = (set_terminate_fn)linker::dlsym(
        g_libcxx_handle, "_ZSt13set_terminatePFvvE");
    g_cxa_current_exception_type = (const std::type_info* (*)())linker::dlsym(
        g_libcxx_handle, "__cxa_current_exception_type");
    if (!setterm) {
        fprintf(stderr, "[ndk-terminate] _ZSt13set_terminatePFvvE not found\n");
        return;
    }
    setterm(mcpelauncher_ndk_terminate);
    fprintf(stderr, "[ndk-terminate] installed handler in libc++_shared.so (cxa_type=%p)\n",
            (void*)g_cxa_current_exception_type);
}

void JniSupport::startGame(ANativeActivity_createFunc *activityOnCreate) {
    FakeJni::LocalFrame frame (vm);

    vm.attachLibrary("libminecraftpe.so", "", {linker::dlopen, linker::dlsym, linker::dlclose});
    // Register XAL platform stubs IMMEDIATELY after libminecraftpe loads,
    // before any other patches. XAL may cache handler state on its first
    // async operation; setting handlers early avoids the race.
    xal_platform::registerStubs();
    patchV8RwxFlag();
    patchHeadphonesNoOp();
    // patchCxaThrowNoOp(); // disabled — globally suppressing __cxa_throw caused recursive abort
    installNdkTerminateHandler();

    auto clz = vm.findClass("android/os/Build$VERSION");
    auto clzRef = (jclass) frame.getJniEnv().createLocalReference(std::const_pointer_cast<FakeJni::JClass>(clz));
    auto sdkInt = frame.getJniEnv().GetStaticFieldID(clzRef, "SDK_INT", "I");
    jint test = frame.getJniEnv().GetStaticIntField(clzRef, sdkInt);
    if (test != 27)
        abort();

    activity = std::make_shared<MainActivity>();
    activityRef = vm.createGlobalReference(activity);

    activity->textInput = &textInput;
    activity->quitCallback = [this]() { requestExitGame(); };
    activity->storageDirectory = PathHelper::getPrimaryDataDirectory();
    assetManager = std::make_unique<FakeAssetManager>(PathHelper::getGameDir() + "/assets");

    XboxLiveHelper::getInstance().setJvm(&vm);

    nativeActivity.callbacks = &nativeActivityCallbacks;
    nativeActivity.vm = (JavaVM *) &vm;
    nativeActivity.assetManager = (AAssetManager *) assetManager.get();
    nativeActivity.env = (JNIEnv *) &frame.getJniEnv();
    nativeActivity.internalDataPath = "/internal";
    nativeActivity.externalDataPath = "/external";
    nativeActivity.clazz = activityRef;
    nativeActivity.sdkVersion = activity->getAndroidVersion();

    Log::trace("JniSupport", "Invoking nativeRegisterThis\n");
    auto registerThis = activity->getClass().getMethod("()V", "nativeRegisterThis");
    registerThis->invoke(frame.getJniEnv(), activity.get());

    Log::trace("JniSupport", "Invoking ANativeActivity_onCreate\n");
    activityOnCreate(&nativeActivity, nullptr, 0);

    Log::trace("JniSupport", "Invoking start activity callbacks\n");
    nativeActivityCallbacks.onInputQueueCreated(&nativeActivity, inputQueue);
    nativeActivityCallbacks.onNativeWindowCreated(&nativeActivity, window);
    nativeActivityCallbacks.onStart(&nativeActivity);
    nativeActivityCallbacks.onResume(&nativeActivity);
}

void JniSupport::startGameActivity(GameActivity_createFunc *activityOnCreate) {
    useGameActivity = true;
    FakeJni::LocalFrame frame (vm);

    vm.attachLibrary("libminecraftpe.so", "", {linker::dlopen, linker::dlsym, linker::dlclose});
    // Register XAL platform stubs IMMEDIATELY after libminecraftpe loads,
    // before any other patches. XAL may cache handler state on its first
    // async operation; setting handlers early avoids the race.
    xal_platform::registerStubs();
    patchV8RwxFlag();
    patchHeadphonesNoOp();
    // patchCxaThrowNoOp(); // disabled — globally suppressing __cxa_throw caused recursive abort
    installNdkTerminateHandler();

    auto clz = vm.findClass("android/os/Build$VERSION");
    auto clzRef = (jclass) frame.getJniEnv().createLocalReference(std::const_pointer_cast<FakeJni::JClass>(clz));
    auto sdkInt = frame.getJniEnv().GetStaticFieldID(clzRef, "SDK_INT", "I");
    jint test = frame.getJniEnv().GetStaticIntField(clzRef, sdkInt);
    if (test != 27)
        abort();

    activity = std::make_shared<MainActivity>();
    activityRef = vm.createGlobalReference(activity);

    activity->textInput = &textInput;
    activity->quitCallback = [this]() { requestExitGame(); };
    activity->storageDirectory = PathHelper::getPrimaryDataDirectory();
    // GameActivity games (1.20+) request assets with "assets/" prefix already included
    // (e.g. "assets/bootstrap.json"). Detect the directory layout:
    //   - Normal: <game-dir>/assets/bootstrap.json  → root = <game-dir>
    //   - Nested: <game-dir>/assets/assets/bootstrap.json → root = <game-dir>/assets
    {
        std::string gameDir = PathHelper::getGameDir();
        std::string assetRoot;
        if (FileUtil::exists(gameDir + "assets/assets/bootstrap.json")) {
            assetRoot = gameDir + "assets";
            Log::info("JniSupport", "Detected nested asset layout, root='%s'", assetRoot.c_str());
        } else {
            assetRoot = gameDir;
            Log::info("JniSupport", "Detected normal asset layout, root='%s'", assetRoot.c_str());
        }
        assetManager = std::make_unique<FakeAssetManager>(assetRoot);
    }

    XboxLiveHelper::getInstance().setJvm(&vm);

    memset(&gameActivityCallbacks, 0, sizeof(gameActivityCallbacks));

    // Allocate the full NativeCode-sized struct (632 bytes) on the heap
    // to match what initializeNativeCode would allocate
    heapActivity = (GameActivity*)calloc(1, 0x278);
    // Copy the reference to point to heap allocation
    // (gameActivity reference still points to member storage, but we'll use heapActivity)
    heapActivity->callbacks = &gameActivityCallbacks;
    heapActivity->vm = (JavaVM *) &vm;
    heapActivity->assetManager = (AAssetManager *) assetManager.get();
    heapActivity->env = (JNIEnv *) &frame.getJniEnv();
    heapActivity->internalDataPath = strdup("/internal");
    heapActivity->externalDataPath = strdup("/external");
    heapActivity->javaGameActivity = activityRef;
    heapActivity->sdkVersion = activity->getAndroidVersion();
    heapActivity->instance = nullptr;
    heapActivity->obbPath = strdup("/obb");

    // Copy to member for other code that references gameActivity
    memcpy(&gameActivity, heapActivity, sizeof(GameActivity));

    Log::info("JniSupport", "Invoking GameActivity_onCreate (heapActivity=%p, assetManager=%p)",
              (void*)heapActivity, (void*)heapActivity->assetManager);
    activityOnCreate(heapActivity, nullptr, 0);

    Log::info("JniSupport", "GameActivity_onCreate returned, instance=%p", heapActivity->instance);

    // Copy back to member for other code
    memcpy(&gameActivity, heapActivity, sizeof(GameActivity));

    // Call lifecycle callbacks directly — these are function pointers set by
    // GameActivity_onCreate pointing into the game's native_app_glue code.
    // Each call internally writes the correct GameActivity command enum value
    // to the pipe and blocks until the game thread processes it via
    // android_app_pre_exec_cmd / onAppCmd / android_app_post_exec_cmd.
    // No sleep needed: GameActivity_onCreate already blocks until running == 1.
    Log::info("JniSupport", "Calling GameActivity lifecycle callbacks directly");
    if (gameActivityCallbacks.onStart) {
        Log::info("JniSupport", "Calling onStart");
        gameActivityCallbacks.onStart(heapActivity);
    }
    if (gameActivityCallbacks.onResume) {
        Log::info("JniSupport", "Calling onResume");
        gameActivityCallbacks.onResume(heapActivity);
    }
    if (gameActivityCallbacks.onNativeWindowCreated) {
        Log::info("JniSupport", "Calling onNativeWindowCreated(window=%p)", (void*)window);
        gameActivityCallbacks.onNativeWindowCreated(heapActivity, window);
    }
    if (gameActivityCallbacks.onNativeWindowResized) {
        int w = options.windowWidth, h = options.windowHeight;
        Log::info("JniSupport", "Calling onNativeWindowResized(window=%p, %dx%d)", (void*)window, w, h);
        gameActivityCallbacks.onNativeWindowResized(heapActivity, window, w, h);
    }
    if (gameActivityCallbacks.onWindowFocusChanged) {
        Log::info("JniSupport", "Calling onWindowFocusChanged(true)");
        gameActivityCallbacks.onWindowFocusChanged(heapActivity, true);
    }
    Log::info("JniSupport", "All lifecycle callbacks completed");
}

void JniSupport::stopGame() {
    FakeJni::LocalFrame frame (vm);

    if (useGameActivity) {
        Log::trace("JniSupport", "Invoking stop GameActivity callbacks\n");
        if (gameActivityCallbacks.onPause)
            gameActivityCallbacks.onPause(&gameActivity);
        if (gameActivityCallbacks.onStop)
            gameActivityCallbacks.onStop(&gameActivity);
        if (gameActivityCallbacks.onDestroy)
            gameActivityCallbacks.onDestroy(&gameActivity);
    } else {
        Log::trace("JniSupport", "Invoking stop activity callbacks\n");
        nativeActivityCallbacks.onPause(&nativeActivity);
        nativeActivityCallbacks.onStop(&nativeActivity);
        nativeActivityCallbacks.onDestroy(&nativeActivity);
    }

    Log::trace("JniSupport", "Waiting for looper clean up\n");
    std::unique_lock<std::mutex> lock (gameExitMutex);
    gameExitCond.wait(lock, [this]{ return !looperRunning; });
}

void JniSupport::waitForGameExit() {
    std::unique_lock<std::mutex> lock (gameExitMutex);
    gameExitCond.wait(lock, [this]{ return gameExitVal; });
}

void JniSupport::requestExitGame() {
    std::unique_lock<std::mutex> lock (gameExitMutex);
    gameExitVal = true;
    gameExitCond.notify_all();
    std::thread([this]() {
        JniSupport::stopGame();
        exit(0);
    }).detach();
}

void JniSupport::setLooperRunning(bool running) {
    std::unique_lock<std::mutex> lock (gameExitMutex);
    looperRunning = running;
    if (!running)
        gameExitCond.notify_all();
}

void JniSupport::onWindowCreated(ANativeWindow *window, AInputQueue *inputQueue) {
    // Note on thread safety: This code is fine thread-wise because ANativeActivity_onCreate locks until the thread is
    // initialized; the thread initialization code runs ALooper_prepare before signaling it's ready.
    this->window = window;
    this->inputQueue = inputQueue;
}

void JniSupport::onWindowClosed() {
    FakeJni::LocalFrame frame (vm);
    auto shutdown = activity->getClass().getMethod("()V", "nativeShutdown");
    shutdown->invoke(frame.getJniEnv(), activity.get());
}

void JniSupport::onWindowResized(int newWidth, int newHeight) {
    FakeJni::LocalFrame frame (vm);
    auto resize = activity->getClass().getMethod("(II)V", "nativeResize");
    if (resize)
        resize->invoke(frame.getJniEnv(), activity.get(), newWidth, newHeight);
}

void JniSupport::onSetTextboxText(std::string const &text) {
    FakeJni::LocalFrame frame (vm);
    auto setText = activity->getClass().getMethod("(Ljava/lang/String;)V", "nativeSetTextboxText");
    if (setText) {
        auto str = std::make_shared<FakeJni::JString>(text);
        setText->invoke(frame.getJniEnv(), activity.get(), frame.getJniEnv().createLocalReference(str));
    }
}

void JniSupport::onReturnKeyPressed() {
    FakeJni::LocalFrame frame (vm);
    auto returnPressed = activity->getClass().getMethod("()V", "nativeReturnKeyPressed");
    if (returnPressed)
        returnPressed->invoke(frame.getJniEnv(), activity.get());
}

// AndroidX game-activity uses these axis indices for X/Y inside the
// pointer's axisValues array (see motion event MotionEvent.AXIS_X = 0,
// AXIS_Y = 1 in Android's source).
#define MCPE_AXIS_X 0
#define MCPE_AXIS_Y 1

void JniSupport::onTouchEvent(int32_t action, int32_t pointerId, float x, float y, int32_t button) {
    if (!useGameActivity || !heapActivity || !gameActivityCallbacks.onTouchEvent)
        return;
    // Bedrock has its OWN allocator (not macOS libsystem_malloc). Its
    // `operator delete` at libminecraftpe._ZdlPv calls a vtable method on a
    // private heap object. If we allocate via host malloc/calloc, Bedrock's
    // delete asserts "pointer not allocated by me" → abort.
    // Solution: dlsym Bedrock's `operator new` (_Znwm) and allocate through it.
    typedef void* (*BedrockNewFn)(size_t);
    static BedrockNewFn bedrockNew = []() -> BedrockNewFn {
        void* h = linker::dlopen("libminecraftpe.so", 0);
        return h ? (BedrockNewFn) linker::dlsym(h, "_Znwm") : nullptr;
    }();
    auto *ev = bedrockNew
        ? (GameActivityMotionEvent*) bedrockNew(sizeof(GameActivityMotionEvent))
        : (GameActivityMotionEvent*) calloc(1, sizeof(GameActivityMotionEvent));
    if (!ev) return;
    memset(ev, 0, sizeof(*ev));
    ev->deviceId = 0;
    ev->source = AINPUT_SOURCE_TOUCHSCREEN;
    ev->action = action;
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    int64_t nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    ev->eventTime = nanos;
    ev->downTime = nanos;
    ev->flags = 0;
    ev->metaState = 0;
    ev->actionButton = button;
    ev->buttonState = (action == AMOTION_EVENT_ACTION_DOWN) ? button : 0;
    ev->classification = 0;
    ev->edgeFlags = 0;
    ev->pointerCount = 1;
    ev->pointers[0].id = pointerId;
    ev->pointers[0].toolType = 3; // AMOTION_EVENT_TOOL_TYPE_MOUSE
    ev->pointers[0].axisValues[MCPE_AXIS_X] = x;
    ev->pointers[0].axisValues[MCPE_AXIS_Y] = y;
    ev->pointers[0].rawX = x;
    ev->pointers[0].rawY = y;
    ev->precisionX = 1.0f;
    ev->precisionY = 1.0f;
    gameActivityCallbacks.onTouchEvent(heapActivity, ev);
    // Bedrock owns ev now and frees it via GameActivityMotionEvent_destroy.
}

void JniSupport::onKeyEvent(bool isDown, int32_t androidKeyCode, int32_t metaState) {
    if (!useGameActivity || !heapActivity)
        return;
    auto cb = isDown ? gameActivityCallbacks.onKeyDown : gameActivityCallbacks.onKeyUp;
    if (!cb)
        return;
    // Allocate via Bedrock's allocator (see onTouchEvent comment).
    typedef void* (*BedrockNewFn)(size_t);
    static BedrockNewFn bedrockNew = []() -> BedrockNewFn {
        void* h = linker::dlopen("libminecraftpe.so", 0);
        return h ? (BedrockNewFn) linker::dlsym(h, "_Znwm") : nullptr;
    }();
    auto *ev = bedrockNew
        ? (GameActivityKeyEvent*) bedrockNew(sizeof(GameActivityKeyEvent))
        : (GameActivityKeyEvent*) calloc(1, sizeof(GameActivityKeyEvent));
    if (!ev) return;
    memset(ev, 0, sizeof(*ev));
    ev->deviceId = 0;
    ev->source = AINPUT_SOURCE_KEYBOARD;
    ev->action = isDown ? AKEY_EVENT_ACTION_DOWN : AKEY_EVENT_ACTION_UP;
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    int64_t nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    ev->eventTime = nanos;
    ev->downTime = nanos;
    ev->flags = 0;
    ev->metaState = metaState;
    ev->modifiers = metaState;
    ev->repeatCount = 0;
    ev->keyCode = androidKeyCode;
    ev->scanCode = androidKeyCode;
    cb(heapActivity, ev);
}

void JniSupport::setGameControllerConnected(int devId, bool connected) {
    static auto addedMethod = JellyBeanDeviceManager::getDescriptor()->getMethod("(I)V", "onInputDeviceAddedNative");
    static auto removedMethod = JellyBeanDeviceManager::getDescriptor()->getMethod("(I)V", "onInputDeviceRemovedNative");

    FakeJni::LocalFrame frame (vm);
    if (connected && addedMethod)
        addedMethod->invoke(frame.getJniEnv(), nullptr, devId);
    else if (connected && removedMethod)
        removedMethod->invoke(frame.getJniEnv(), nullptr, devId);
}