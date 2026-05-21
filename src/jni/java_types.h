#pragma once

#include <fake-jni/fake-jni.h>

class File : public FakeJni::JObject {

public:
    DEFINE_CLASS_NAME("java/io/File")

    std::string path;

    explicit File(std::string path) : path(std::move(path)) {
    }

    std::shared_ptr<FakeJni::JString> getPath() {
        return std::make_shared<FakeJni::JString>(path.c_str());
    }

};

class IBinder : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("android/os/IBinder")
};

class View : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("android/view/View")

    std::shared_ptr<IBinder> getWindowToken() {
        return std::make_shared<IBinder>();
    }
};

class Window : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("android/view/Window")

    std::shared_ptr<View> getDecorView() {
        return std::make_shared<View>();
    }
};

class Display : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("android/view/Display")

    FakeJni::JFloat getRefreshRate() {
        return 60.0f;
    }

    FakeJni::JLong getAppVsyncOffsetNanos() {
        return 0;
    }

    FakeJni::JLong getPresentationDeadlineNanos() {
        return 16666667L; // ~60fps
    }
};

class WindowManager : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("android/view/WindowManager")

    std::shared_ptr<Display> getDefaultDisplay() {
        return std::make_shared<Display>();
    }
};

class InputMethodManager : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("android/view/inputmethod/InputMethodManager")

    FakeJni::JBoolean showSoftInput(std::shared_ptr<View> view, FakeJni::JInt flags) {
        return false;
    }

    FakeJni::JBoolean hideSoftInputFromWindow(std::shared_ptr<IBinder> token, FakeJni::JInt flags) {
        return false;
    }
};

class ClassLoader : public FakeJni::JObject {

public:
    DEFINE_CLASS_NAME("java/lang/ClassLoader")

    static std::shared_ptr<ClassLoader> getInstance() {
        static std::shared_ptr<ClassLoader> instance (new ClassLoader);
        return instance;
    }

    std::shared_ptr<FakeJni::JClass> loadClass(std::shared_ptr<FakeJni::JString> str) {
        FakeJni::JniEnvContext context;
        auto result = std::const_pointer_cast<FakeJni::JClass>(
                context.getJniEnv().getVM().findClass(str->asStdString().c_str()));
        if (!result) {
            fprintf(stderr, "ClassLoader.loadClass: NOT FOUND '%s'\n", str->asStdString().c_str());
        }
        return result;
    }

    std::shared_ptr<FakeJni::JClass> findClass(std::shared_ptr<FakeJni::JString> str) {
        return loadClass(str);
    }

};