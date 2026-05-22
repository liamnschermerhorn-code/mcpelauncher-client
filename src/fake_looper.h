#pragma once

#include <android/looper.h>
#include <memory>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <vector>
#include <functional>
#include <game_window.h>
#include "jni/jni_support.h"
#include "window_callbacks.h"
#include "fake_inputqueue.h"

class FakeLooper {

private:
    static JniSupport* jniSupport;
    static thread_local std::unique_ptr<FakeLooper> currentLooper;
    static std::atomic<FakeLooper*> globalLooper;

    struct EventEntry {
        int fd, ident, events;
        void *data;

        EventEntry() : ident(-1) {}
        EventEntry(int fd, int ident, int events, void *data) : fd(fd), ident(ident), events(events), data(data) {}

        void fill(int *outFd, void **outData) const {
            if (outFd) *outFd = fd;
            if (outData) *outData = data;
        }

        operator bool const() {
            return ident != -1;
        }
    };
    EventEntry androidEvent;
    EventEntry inputEntry;
    FakeInputQueue fakeInputQueue;

    std::shared_ptr<GameWindow> associatedWindow;
    std::shared_ptr<WindowCallbacks> associatedWindowCallbacks;

    std::mutex pendingMutex;
    std::condition_variable pendingCV;
    std::vector<std::function<void()>> pendingCallbacks;

public:
    void postCallback(std::function<void()> cb) {
        {
            std::lock_guard<std::mutex> lock(pendingMutex);
            pendingCallbacks.push_back(std::move(cb));
        }
        pendingCV.notify_one();
    }
    void wake() {
        pendingCV.notify_one();
    }
    static void setJniSupport(JniSupport *support) {
        jniSupport = support;
    }

    ~FakeLooper();

    void prepare();

    int addFd(int fd, int ident, int events, ALooper_callbackFunc callback, void *data);

    void attachInputQueue(int ident, ALooper_callbackFunc callback, void *data);

    int pollAll(int timeoutMillis, int *outFd, int *outEvents, void **outData);

    // Pop pending input events from fakeInputQueue and dispatch them to
    // GameActivity callbacks. Called from the render thread via the
    // FakeEGL pre-swap hook.
    void drainInputToGameActivity();


    static void initHybrisHooks(std::unordered_map<std::string, void*> &syms);

    static FakeLooper* getGlobalLooper() {
        return globalLooper.load();
    }

    static ANativeWindow* getGlobalWindow() {
        auto* looper = globalLooper.load();
        if (looper && looper->associatedWindow)
            return (ANativeWindow*)(void*)looper->associatedWindow.get();
        return nullptr;
    }

};