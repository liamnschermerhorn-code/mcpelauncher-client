#pragma once

#include <fake-jni/fake-jni.h>
#include "java_types.h"
#include "../text_input_handler.h"
#include "../main.h"
#include <ctime>

class BuildVersion : public FakeJni::JObject {

public:
    DEFINE_CLASS_NAME("android/os/Build$VERSION")

    static FakeJni::JInt SDK_INT;

};

class Context : public FakeJni::JObject {

public:
    DEFINE_CLASS_NAME("android/content/Context")

    virtual std::shared_ptr<File> getFilesDir() = 0;

    virtual std::shared_ptr<File> getCacheDir() = 0;

    std::shared_ptr<ClassLoader> getClassLoader() {
        return ClassLoader::getInstance();
    }

    std::shared_ptr<Context> getApplicationContext() {
        return std::static_pointer_cast<Context>(shared_from_this());
    }

};

class ContextWrapper : public Context {

public:
    DEFINE_CLASS_NAME("android/content/ContextWrapper", Context)

};

class Activity : public ContextWrapper {

public:
    DEFINE_CLASS_NAME("android/app/Activity", ContextWrapper)

    std::shared_ptr<WindowManager> getWindowManager() {
        return std::make_shared<WindowManager>();
    }
};

class NativeActivity : public Activity {

public:
    DEFINE_CLASS_NAME("android/app/NativeActivity", Activity)

};

class HardwareInfo : public FakeJni::JObject {

public:
    DEFINE_CLASS_NAME("com/mojang/minecraftpe/HardwareInformation")

    static std::shared_ptr<FakeJni::JString> getAndroidVersion() {
        return std::make_shared<FakeJni::JString>("Linux");
    }

};

// Placeholder classes so MainActivity's stub return types map to the correct
// JNI signatures (Lcom/mojang/minecraftpe/X;). No methods needed — game only
// queries existence + invokes simple lookups that we return as null/no-op.
class BatteryMonitor : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/mojang/minecraftpe/BatteryMonitor")
};

class ThermalMonitor : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/mojang/minecraftpe/ThermalMonitor")
};

class AppExitInfoHelper : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/mojang/minecraftpe/AppExitInfoHelper")
};

// NotificationListenerService: the game polls getDeviceRegistrationToken()
// to wait for a Firebase Messaging device token before proceeding past
// setup. We don't actually receive push notifications on macOS, but the
// game just needs the call to return a non-empty string to stop polling.
class NotificationListenerService : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/mojang/minecraftpe/NotificationListenerService")

    // Called as a STATIC method by Bedrock (per fake-jni FATAL log).
    static std::shared_ptr<FakeJni::JString> getDeviceRegistrationToken() {
        return std::make_shared<FakeJni::JString>(
            "fake-mac-token-00000000-0000-4000-8000-000000000001");
    }
};

class CrashManager : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/mojang/minecraftpe/CrashManager")

    std::shared_ptr<FakeJni::JString> getCrashUploadURI() {
        return std::make_shared<FakeJni::JString>("");
    }
    std::shared_ptr<FakeJni::JString> getExceptionUploadURI() {
        return std::make_shared<FakeJni::JString>("");
    }
    std::shared_ptr<FakeJni::JString> uploadCrashFile(
        std::shared_ptr<FakeJni::JString>,
        std::shared_ptr<FakeJni::JString>,
        std::shared_ptr<FakeJni::JString>) {
        return std::make_shared<FakeJni::JString>("");
    }
};

class MainActivity : public NativeActivity {

private:
    bool ignoreNextHideKeyboard = false;

public:
    DEFINE_CLASS_NAME("com/mojang/minecraftpe/MainActivity", NativeActivity)

    std::string storageDirectory;
    TextInputHandler *textInput = nullptr;
    std::function<void ()> quitCallback;

    int getAndroidVersion() {
        return 27;
    }

    FakeJni::JBoolean isNetworkEnabled(FakeJni::JBoolean wifi) {
        return true;
    }

    std::shared_ptr<FakeJni::JString> getLocale() {
        return std::make_shared<FakeJni::JString>("en");
    }

    std::shared_ptr<FakeJni::JString> getDeviceModel() {
        return std::make_shared<FakeJni::JString>("Linux");
    }

    std::shared_ptr<File> getFilesDir() override {
        return std::make_shared<File>(storageDirectory);
    }

    std::shared_ptr<File> getCacheDir() override {
        return std::make_shared<File>(storageDirectory);
    }

    std::shared_ptr<FakeJni::JString> getExternalStoragePath() {
        return std::make_shared<FakeJni::JString>(storageDirectory);
    }

    std::shared_ptr<FakeJni::JString> getInternalStoragePath() {
        fprintf(stderr, "getInternalStoragePath called, returning '%s'\n", storageDirectory.c_str());
        return std::make_shared<FakeJni::JString>(storageDirectory);
    }

    std::shared_ptr<FakeJni::JString> getLegacyDeviceID() {
        return std::make_shared<FakeJni::JString>("");
    }

    void setCachedDeviceId(std::shared_ptr<FakeJni::JString> deviceId) {
        // no-op
    }

    FakeJni::JBoolean hasWriteExternalStoragePermission() {
        return true;
    }

    std::shared_ptr<HardwareInfo> getHardwareInfo() {
        return std::make_shared<HardwareInfo>();
    }

    std::shared_ptr<FakeJni::JString> createUUID();

    std::shared_ptr<FakeJni::JByteArray> getFileDataBytes(std::shared_ptr<FakeJni::JString> path) {
        return std::make_shared<FakeJni::JByteArray>();
    }

    std::shared_ptr<FakeJni::JArray<FakeJni::JString>> getIPAddresses() {
        return std::make_shared<FakeJni::JArray<FakeJni::JString>>();
    }

    std::shared_ptr<FakeJni::JArray<FakeJni::JString>> getBroadcastAddresses() {
        return std::make_shared<FakeJni::JArray<FakeJni::JString>>();
    }

    void showKeyboard(std::shared_ptr<FakeJni::JString> text, FakeJni::JInt maxLen, FakeJni::JBoolean ignored,
            FakeJni::JBoolean ignored2, FakeJni::JBoolean multiline) {
        ignoreNextHideKeyboard = false;
        if (textInput)
            textInput->enable(text->asStdString(), multiline);
    }

    void hideKeyboard() {
        if (ignoreNextHideKeyboard) {
            ignoreNextHideKeyboard = false;
            return;
        }
        if (textInput)
            textInput->disable();
    }

    void updateTextboxText(std::shared_ptr<FakeJni::JString> newText) {
        if (textInput)
            textInput->update(newText->asStdString());
        ignoreNextHideKeyboard = true;
    }

    FakeJni::JInt getCursorPosition() {
        ignoreNextHideKeyboard = false;
        if (textInput)
            return textInput->getCursorPosition();
        return 0;
    }

    FakeJni::JLong getUsedMemory();

    FakeJni::JLong getFreeMemory();

    FakeJni::JLong getTotalMemory();

    FakeJni::JLong getMemoryLimit();

    FakeJni::JLong getAvailableMemory();

    void pickImage(FakeJni::JLong callback);

    FakeJni::JInt getDisplayWidth() { return options.windowWidth; }
    FakeJni::JInt getDisplayHeight() { return options.windowHeight; }
    FakeJni::JInt getScreenWidth() { return options.windowWidth; }
    FakeJni::JInt getScreenHeight() { return options.windowHeight; }

    FakeJni::JInt getPlatformDpi() {
        return 160;
    }

    FakeJni::JBoolean isTablet() {
        return false;
    }

    void tick() {
        // Game tick — called every frame by the game loop
    }

    FakeJni::JInt checkLicense() {
        return 0; // 0 = licensed
    }

    std::shared_ptr<FakeJni::JObject> getSystemService(std::shared_ptr<FakeJni::JString> name) {
        if (name && name->asStdString() == "window") {
            return std::make_shared<WindowManager>();
        }
        if (name && name->asStdString() == "input_method") {
            return std::make_shared<InputMethodManager>();
        }
        return nullptr;
    }

    std::shared_ptr<FakeJni::JString> getPlatformStringVar(FakeJni::JInt type) {
        return std::make_shared<FakeJni::JString>("");
    }

    std::shared_ptr<Window> getWindow() {
        return std::make_shared<Window>();
    }

    void deviceIdCorrelationStart() {}

    void initiateUserInput(FakeJni::JInt type) {}

    std::shared_ptr<FakeJni::JArray<FakeJni::JString>> getUserInputString() {
        return std::make_shared<FakeJni::JArray<FakeJni::JString>>();
    }

    void quit() {
        if (quitCallback) quitCallback();
    }

    // ---- preemptive stubs to prevent bad_function_call from empty JNI calls ----
    // The game queries these via JNI; without stubs, fake-jni returns null
    // jmethodID and downstream std::function<> wrappers throw bad_function_call.
    // Return sensible defaults / no-ops.
    void acquireMulticast() {}
    void releaseMulticast() {}
    void initializeMulticast() {}
    FakeJni::JBoolean isMulticastHeld() { return false; }
    void setMulticastReferenceCounting(FakeJni::JBoolean) {}
    void buyGame() {}
    void copyToPickedFile(std::shared_ptr<FakeJni::JString>) {}
    std::shared_ptr<FakeJni::JString> getAccessToken() {
        return std::make_shared<FakeJni::JString>("");
    }
    std::shared_ptr<BatteryMonitor> getBatteryMonitor() { return nullptr; }
    FakeJni::JInt getCaretPosition() {
        if (textInput) return textInput->getCursorPosition();
        return 0;
    }
    void setCaretPosition(FakeJni::JInt) {}
    std::shared_ptr<FakeJni::JString> getClientId() {
        return std::make_shared<FakeJni::JString>("");
    }
    FakeJni::JLong getDebugMemoryInfo(std::shared_ptr<FakeJni::JString>) { return 0; }
    std::shared_ptr<FakeJni::JIntArray> getImageData(std::shared_ptr<FakeJni::JString>) {
        return std::make_shared<FakeJni::JIntArray>();
    }
    FakeJni::JBoolean getIsRunningInBrowserStack() { return false; }
    FakeJni::JFloat getKeyboardHeight() { return 0.0f; }
    std::shared_ptr<FakeJni::JString> getLegacyExternalStoragePath(std::shared_ptr<FakeJni::JString>) {
        // Return empty string: there's no separate legacy storage on macOS,
        // so Bedrock should not prompt to migrate. Returning the same path
        // as getExternalStoragePath confuses Bedrock into showing a no-op
        // "New storage location" migration prompt that blocks startup.
        return std::make_shared<FakeJni::JString>("");
    }
    std::shared_ptr<FakeJni::JString> getProfileId() {
        return std::make_shared<FakeJni::JString>("");
    }
    std::shared_ptr<FakeJni::JString> getProfileName() {
        return std::make_shared<FakeJni::JString>("");
    }
    std::shared_ptr<FakeJni::JString> getSecureStorageKey(std::shared_ptr<FakeJni::JString>) {
        return std::make_shared<FakeJni::JString>("");
    }
    void setSecureStorageKey(std::shared_ptr<FakeJni::JString>, std::shared_ptr<FakeJni::JString>) {}
    std::shared_ptr<ThermalMonitor> getThermalMonitor() { return nullptr; }
    FakeJni::JLong getUsableSpace(std::shared_ptr<FakeJni::JString>) { return 1024LL * 1024LL * 1024LL * 16; /* 16 GB */ }
    FakeJni::JBoolean hasBuyButtonWhenInvalidLicense() { return false; }
    std::shared_ptr<AppExitInfoHelper> initializeAppExitInfoHelper() { return nullptr; }
    std::shared_ptr<CrashManager> initializeCrashManager(std::shared_ptr<FakeJni::JString>, std::shared_ptr<FakeJni::JString>) {
        return nullptr;
    }
    FakeJni::JBoolean isTextToSpeechInProgress() { return false; }
    void launchUri(std::shared_ptr<FakeJni::JString>) {}
    void lockCursor() {}
    void unlockCursor() {}
    void openAndroidAppSettings() {}
    void openFile() {}
    void postScreenshotToFacebook(std::shared_ptr<FakeJni::JString>, FakeJni::JInt, FakeJni::JInt, std::shared_ptr<FakeJni::JIntArray>) {}
    void requestStoragePermission(FakeJni::JInt) {}
    void saveFile(std::shared_ptr<FakeJni::JString>) {}
    void setClipboard(std::shared_ptr<FakeJni::JString>) {}
    void setFileDialogCallback(FakeJni::JLong) {}
    void setTTSLanguage(std::shared_ptr<FakeJni::JString>) {}
    void startTextToSpeech(std::shared_ptr<FakeJni::JString>) {}
    void stopTextToSpeech() {}
    FakeJni::JBoolean supportsTTSLanguage(std::shared_ptr<FakeJni::JString>) { return false; }
    void share(std::shared_ptr<FakeJni::JString>, std::shared_ptr<FakeJni::JString>, std::shared_ptr<FakeJni::JString>) {}
    void shareFile(std::shared_ptr<FakeJni::JString>, std::shared_ptr<FakeJni::JString>, std::shared_ptr<FakeJni::JString>) {}
    FakeJni::JBoolean supportsSizeQuery(std::shared_ptr<FakeJni::JString>) { return false; }
    void updateLocalization(std::shared_ptr<FakeJni::JString>, std::shared_ptr<FakeJni::JString>) {}

    void runNativeCallbackOnUiThread(FakeJni::JLong h);

    FakeJni::JBoolean isChromebook() {
        return false;
    }

    FakeJni::JLong getTimeFromProcessStart() {
        static struct timespec startTime = []() {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            return ts;
        }();
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        return (now.tv_sec - startTime.tv_sec) * 1000LL +
               (now.tv_nsec - startTime.tv_nsec) / 1000000LL;
    }

    FakeJni::JLong getLowMemoryThreshold() {
        return 256 * 1024 * 1024LL; // 256 MB
    }

    FakeJni::JBoolean hasHardwareKeyboard() {
        return true;
    }

    FakeJni::JBoolean isTTSEnabled() {
        return false;
    }

    FakeJni::JBoolean isTTSInstalled() {
        return false;
    }

    FakeJni::JInt getAPIVersion(std::shared_ptr<FakeJni::JString> api) {
        return 0;
    }

    FakeJni::JInt getUserInputStatus() {
        return 0;
    }

    void setIsPowerVR(FakeJni::JBoolean val) {}
    void setKeepScreenOnFlag(FakeJni::JBoolean val) {}
    void setVolume(FakeJni::JFloat vol) {}
    void vibrate(FakeJni::JInt duration) {}
    void displayDialog(FakeJni::JInt type) {}

    std::shared_ptr<FakeJni::JString> getTextBoxBackend() {
        return std::make_shared<FakeJni::JString>("");
    }

    void setTextBoxBackend(std::shared_ptr<FakeJni::JString> backend) {}

    FakeJni::JInt getKeyFromKeyCode(FakeJni::JInt keyCode, FakeJni::JInt metaState, FakeJni::JInt deviceId) {
        return 0;
    }

    FakeJni::JLong calculateAvailableDiskFreeSpace(std::shared_ptr<FakeJni::JString> path) {
        return 10LL * 1024 * 1024 * 1024; // 10 GB
    }
};

class JellyBeanDeviceManager : public FakeJni::JObject {

public:
    DEFINE_CLASS_NAME("com/mojang/minecraftpe/input/JellyBeanDeviceManager")

};