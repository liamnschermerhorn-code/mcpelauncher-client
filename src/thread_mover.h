#pragma once

#include <unordered_map>
#include <atomic>
#include <future>

class ThreadMover {

private:
    static ThreadMover instance;

    std::atomic_bool armed = false;
    std::atomic_bool main_thread_started = false;

    struct main_thread_info {
        void *(*main_thread_fn)(void *);
        void *main_thread_arg;
    };

    std::promise<main_thread_info> main_thread_promise;

    ThreadMover() = default;

public:
    static void hookLibC(std::unordered_map<std::string, void*> &syms);

    static void arm() { instance.armed = true; }

    static void executeMainThread();

    // The android_app* pointer captured from the first pthread_create arg
    static std::atomic<void*> capturedArg;

};