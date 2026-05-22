#pragma once

#include "main_activity.h"
#include "store.h"
#include "../fake_assetmanager.h"
#include <baron/baron.h>
#include <android/native_activity.h>
#include "../game_activity.h"
#include <game_window.h>
#include <condition_variable>
#include <mutex>
#include <cstdint>
#include "../text_input_handler.h"

struct JniSupport {

private:
    struct NativeEntry {
        const char *name;
        const char *sig;
    };

    Baron::Jvm vm;
    ANativeActivityCallbacks nativeActivityCallbacks;
    ANativeActivity nativeActivity;
    GameActivityCallbacks gameActivityCallbacks;
    // The AGDK's NativeCode struct that contains GameActivity is 632 bytes (0x278),
    // much larger than our 80-byte GameActivity header. GameActivity_onCreate accesses
    // internal fields at offsets up to 0x150+. We must allocate the full size.
    static constexpr size_t GAME_ACTIVITY_ALLOC_SIZE = 0x278; // 632 bytes
    alignas(16) uint8_t gameActivityStorage[GAME_ACTIVITY_ALLOC_SIZE] = {};
    GameActivity& gameActivity = *reinterpret_cast<GameActivity*>(gameActivityStorage);
    // The actual heap-allocated GameActivity* passed to GameActivity_onCreate.
    // We must invoke input callbacks (onTouchEvent/onKeyDown/onKeyUp) with this
    // same pointer because the game caches it during onCreate.
    GameActivity* heapActivity = nullptr;
    bool useGameActivity = false;
    std::shared_ptr<MainActivity> activity;
    jobject activityRef;
    std::unique_ptr<FakeAssetManager> assetManager;
    ANativeWindow *window;
    AInputQueue *inputQueue;
    std::condition_variable gameExitCond;
    std::mutex gameExitMutex;
    bool gameExitVal = false, looperRunning = false;
    TextInputHandler textInput;

    void registerJniClasses();

    void registerNatives(std::shared_ptr<FakeJni::JClass const> clazz, std::vector<NativeEntry> entries,
                         void *(*symResolver)(const char *));

public:
    JniSupport();

    void registerMinecraftNatives(void *(*symResolver)(const char *));

    void startGame(ANativeActivity_createFunc *activityOnCreate);

    void startGameActivity(GameActivity_createFunc *activityOnCreate);

    void stopGame();

    void waitForGameExit();

    void requestExitGame();

    void setLooperRunning(bool running);

    void onWindowCreated(ANativeWindow *window, AInputQueue *inputQueue);

    void onWindowClosed();

    void onWindowResized(int newWidth, int newHeight);

    void onSetTextboxText(std::string const &text);

    void onReturnKeyPressed();

    // Dispatch a mouse/touch event to the game via GameActivity's onTouchEvent.
    // x,y are framebuffer pixel coords (already scaled by relativeScale).
    // action is AMOTION_EVENT_ACTION_DOWN / UP / MOVE.
    // button is GLFW button number 1=left, 2=right, 3=middle (0 for move).
    void onTouchEvent(int32_t action, int32_t pointerId, float x, float y, int32_t button);

    // Dispatch a key event to the game via GameActivity's onKeyDown/onKeyUp.
    // androidKeyCode is from mapMinecraftToAndroidKey.
    void onKeyEvent(bool isDown, int32_t androidKeyCode, int32_t metaState);

    void setGameControllerConnected(int devId, bool connected);

    TextInputHandler &getTextInputHandler() { return textInput; }

};