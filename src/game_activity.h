#pragma once

#include <jni.h>
#include <android/asset_manager.h>
#include <android/native_window.h>
#include <android/rect.h>
#include <cstdint>
#include <cstddef>

struct GameActivity;

// Callback for saving instance state
typedef void (*SaveInstanceStateRecallback)(const char *bytes, int len, void *context);

// Stub types for events we don't fully implement yet
struct GameActivityMotionEvent;
struct GameActivityKeyEvent;
struct GameTextInputState;

typedef struct GameActivityCallbacks {
    void (*onStart)(GameActivity* activity);
    void (*onResume)(GameActivity* activity);
    void (*onSaveInstanceState)(GameActivity* activity,
                                SaveInstanceStateRecallback recallback,
                                void* context);
    void (*onPause)(GameActivity* activity);
    void (*onStop)(GameActivity* activity);
    void (*onDestroy)(GameActivity* activity);
    void (*onWindowFocusChanged)(GameActivity* activity, bool hasFocus);
    void (*onNativeWindowCreated)(GameActivity* activity, ANativeWindow* window);
    void (*onNativeWindowResized)(GameActivity* activity, ANativeWindow* window,
                                  int32_t newWidth, int32_t newHeight);
    void (*onNativeWindowRedrawNeeded)(GameActivity* activity,
                                       ANativeWindow* window);
    void (*onNativeWindowDestroyed)(GameActivity* activity,
                                    ANativeWindow* window);
    void (*onConfigurationChanged)(GameActivity* activity);
    void (*onTrimMemory)(GameActivity* activity, int level);
    bool (*onTouchEvent)(GameActivity* activity,
                         const GameActivityMotionEvent* event);
    bool (*onKeyDown)(GameActivity* activity, const GameActivityKeyEvent* event);
    bool (*onKeyUp)(GameActivity* activity, const GameActivityKeyEvent* event);
    void (*onTextInputEvent)(GameActivity* activity,
                             const GameTextInputState* state);
    void (*onWindowInsetsChanged)(GameActivity* activity);
    void (*onContentRectChanged)(GameActivity* activity, const ARect* rect);
    void (*onSoftwareKeyboardVisibilityChanged)(GameActivity* activity,
                                                bool visible);
    bool (*onEditorAction)(GameActivity* activity, int action);
} GameActivityCallbacks;

typedef struct GameActivity {
    GameActivityCallbacks* callbacks;
    JavaVM* vm;
    JNIEnv* env;
    jobject javaGameActivity;
    const char* internalDataPath;
    const char* externalDataPath;
    int32_t sdkVersion;
    void* instance;
    AAssetManager* assetManager;
    const char* obbPath;
} GameActivity;

typedef void GameActivity_createFunc(GameActivity* activity, void* savedState,
                                     size_t savedStateSize);
