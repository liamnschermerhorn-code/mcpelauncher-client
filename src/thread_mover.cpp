#include "thread_mover.h"
#include <log.h>
#include <cstdio>
#include <exception>
#include <cxxabi.h>
#include <typeinfo>
#include <thread>
#include <atomic>
#include <chrono>
#include <GLFW/glfw3.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

ThreadMover ThreadMover::instance;
std::atomic<void*> ThreadMover::capturedArg{nullptr};

struct ThreadWrapperArg {
    void *(*original_fn)(void *);
    void *original_arg;
    int threadNum;
};

void ThreadMover::hookLibC(std::unordered_map<std::string, void *> &syms) {
    using pthread_create_fn = int (*)(void *, const void *, void *(*) (void *), void *);
    static pthread_create_fn pthread_create_orig = (pthread_create_fn) syms["pthread_create"];
    syms["pthread_create"] = (void *) +[](void *thread, const void *attr, void *(*start_routine) (void *), void *arg) {
        static int threadCount = 0;
        threadCount++;
        int myNum = threadCount;
        Log::info("ThreadMover", "pthread_create #%d (fn=%p, arg=%p, armed=%d)",
                  myNum, (void*)start_routine, arg, ThreadMover::instance.armed.load());
        if (ThreadMover::instance.armed.load()) {
            bool expected = false;
            if (ThreadMover::instance.main_thread_started.compare_exchange_strong(expected, true)) {
                Log::info("ThreadMover", "  -> Captured as main thread!");
                ThreadMover::capturedArg.store(arg);
                ThreadMover::instance.main_thread_promise.set_value({start_routine, arg});
                return 0;
            }
        }
        // Wrap thread function to trace entry/exit
        auto* wrapper = new ThreadWrapperArg{start_routine, arg, myNum};
        int ret = pthread_create_orig(thread, attr, +[](void *warg) -> void* {
            auto* w = (ThreadWrapperArg*)warg;
            int num = w->threadNum;
            auto fn = w->original_fn;
            auto a = w->original_arg;
            delete w;
            fprintf(stderr, ">>> Thread #%d STARTED (fn=%p, tid=%p)\n", num, (void*)fn, (void*)pthread_self());
            void* result = nullptr;
            try {
                result = fn(a);
            } catch (const std::exception& e) {
                fprintf(stderr, "*** Thread #%d EXCEPTION: %s\n", num, e.what());
                // Try to demangle the type
                int status = 0;
                const char* name = typeid(e).name();
                char* demangled = abi::__cxa_demangle(name, nullptr, nullptr, &status);
                fprintf(stderr, "*** Thread #%d EXCEPTION TYPE: %s\n", num, demangled ? demangled : name);
                if (demangled) free(demangled);
                fflush(stderr);
            } catch (...) {
                // Try to get info about the current exception
                auto eptr = std::current_exception();
                fprintf(stderr, "*** Thread #%d UNKNOWN EXCEPTION (eptr=%p)\n", num, eptr ? &eptr : nullptr);
                fflush(stderr);
            }
            fprintf(stderr, ">>> Thread #%d EXITED (result=%p)\n", num, result);
            return result;
        }, wrapper);
        Log::info("ThreadMover", "  -> Created real thread (ret=%d)", ret);
        return ret;
    };
}

void ThreadMover::executeMainThread() {
    auto info = ThreadMover::instance.main_thread_promise.get_future().get();
#ifdef __APPLE__
    fprintf(stderr, "[ThreadMover] running game on worker thread; main thread "
                    "enters AppKit event pump\n");

    std::atomic<bool> done{false};
    std::thread worker([&info, &done]() {
        info.main_thread_fn(info.main_thread_arg);
        done.store(true, std::memory_order_release);
    });

    // Main thread: pump AppKit events + drain main dispatch queue until the
    // worker finishes. glfwPollEvents processes NSEvents; CFRunLoopRunInMode
    // drains the dispatch_main queue (so dispatch_sync from worker can run).
    while (!done.load(std::memory_order_acquire)) {
        glfwPollEvents();
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.010, true);
    }
    worker.join();
    fprintf(stderr, "[ThreadMover] game worker exited\n");
#else
    info.main_thread_fn(info.main_thread_arg);
#endif
}