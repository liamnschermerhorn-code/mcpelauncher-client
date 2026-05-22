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

// Layouts below match AndroidX game-activity 2.0.x — same library Bedrock
// 1.20+ is compiled against. Field offsets must be exact or the game reads
// garbage when our launcher dispatches input.

#define GAMEACTIVITY_MAX_NUM_POINTERS_IN_MOTION_EVENT 8
#define GAMEACTIVITY_POINTER_INFO_AXIS_COUNT 48

typedef struct GameActivityPointerAxes {
    int32_t id;
    int32_t toolType;
    float axisValues[GAMEACTIVITY_POINTER_INFO_AXIS_COUNT];
    float rawX;
    float rawY;
} GameActivityPointerAxes;

// CANONICAL AGDK layout (from
// android.googlesource.com/.../game-activity/.../GameActivityEvents.h).
// Historical-sample fields come BEFORE precisionX/Y. Bedrock 1.26's
// GameActivityMotionEvent_destroy() free()s the three pointer fields at
// offsets 0x6c8, 0x6d0, 0x6d8 — those MUST line up with historicalEventTimesMillis,
// historicalEventTimesNanos, historicalAxisValues (calloc keeps them NULL → safe free).
typedef struct GameActivityMotionEvent {
    int32_t deviceId;
    int32_t source;
    int32_t action;
    int64_t eventTime;
    int64_t downTime;
    int32_t flags;
    int32_t metaState;
    int32_t actionButton;
    int32_t buttonState;
    int32_t classification;
    int32_t edgeFlags;
    uint32_t pointerCount;
    GameActivityPointerAxes pointers[GAMEACTIVITY_MAX_NUM_POINTERS_IN_MOTION_EVENT];
    int historySize;
    int64_t* historicalEventTimesMillis;
    int64_t* historicalEventTimesNanos;
    float* historicalAxisValues;
    float precisionX;
    float precisionY;
} GameActivityMotionEvent;

typedef struct GameActivityKeyEvent {
    int32_t deviceId;
    int32_t source;
    int32_t action;
    int64_t eventTime;
    int64_t downTime;
    int32_t flags;
    int32_t metaState;
    int32_t modifiers;
    int32_t repeatCount;
    int32_t keyCode;
    int32_t scanCode;
} GameActivityKeyEvent;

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
