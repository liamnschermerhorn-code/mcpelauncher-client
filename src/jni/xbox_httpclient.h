#pragma once

#include <fake-jni/fake-jni.h>
#include <fake-jni/string.h>
#include <fake-jni/array.h>

#include "java_types.h"
#include "main_activity.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

class HttpClientRequest;

namespace xboxhttp {
    void setVm(FakeJni::Jvm* vm);
    void launchAsync(HttpClientRequest* self, FakeJni::JLong handle);
}

class HttpClientRequest : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/xbox/httpclient/HttpClientRequest")

    std::string url;
    std::string method;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<uint8_t> body;
    int64_t call_handle = 0;
    std::shared_ptr<std::atomic_bool> cancel_flag = std::make_shared<std::atomic_bool>(false);

    HttpClientRequest() {
        fprintf(stderr, "[httpclient] HttpClientRequest() this=%p\n", this);
    }
    explicit HttpClientRequest(std::shared_ptr<Context> ctx) {
        fprintf(stderr, "[httpclient] HttpClientRequest(Context=%p) this=%p\n", ctx.get(), this);
    }

    void setHttpUrl(std::shared_ptr<FakeJni::JString> u) {
        if (u) url = u->asStdString();
        fprintf(stderr, "[httpclient] setHttpUrl this=%p url=%s\n", this, url.c_str());
    }
    void setHttpHeader(std::shared_ptr<FakeJni::JString> name,
                       std::shared_ptr<FakeJni::JString> value) {
        fprintf(stderr, "[httpclient] setHttpHeader this=%p name_ptr=%p value_ptr=%p\n",
                this, name.get(), value.get());
        if (name && value)
            headers.emplace_back(name->asStdString(), value->asStdString());
    }
    void setHttpMethodAndBody(std::shared_ptr<FakeJni::JString> m,
                              FakeJni::JLong /*contentLength*/,
                              std::shared_ptr<FakeJni::JString> /*contentType*/,
                              FakeJni::JLong /*bodyHandle*/) {
        if (m) method = m->asStdString();
        fprintf(stderr, "[httpclient] setHttpMethodAndBody this=%p method=%s\n", this, method.c_str());
    }
    void doRequest(FakeJni::JLong handle) {
        xboxhttp::launchAsync(this, handle);
    }
    void doRequestAsync(FakeJni::JLong handle) {
        xboxhttp::launchAsync(this, handle);
    }
    void cancel() {
        if (cancel_flag) cancel_flag->store(true);
        fprintf(stderr, "[httpclient] cancel this=%p\n", this);
    }
};

class HttpClientResponse : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/xbox/httpclient/HttpClientResponse")

    int32_t status_code = 0;
    std::vector<uint8_t> body;
    std::vector<std::pair<std::string, std::string>> headers;

    HttpClientResponse() = default;

    FakeJni::JInt getResponseCode() { return (FakeJni::JInt)status_code; }
    FakeJni::JInt getNumHeaders() { return (FakeJni::JInt)headers.size(); }
    std::shared_ptr<FakeJni::JString> getHeaderNameAtIndex(FakeJni::JInt i) {
        if (i < 0 || (size_t)i >= headers.size())
            return std::make_shared<FakeJni::JString>("");
        return std::make_shared<FakeJni::JString>(headers[i].first.c_str());
    }
    std::shared_ptr<FakeJni::JString> getHeaderValueAtIndex(FakeJni::JInt i) {
        if (i < 0 || (size_t)i >= headers.size())
            return std::make_shared<FakeJni::JString>("");
        return std::make_shared<FakeJni::JString>(headers[i].second.c_str());
    }
    std::shared_ptr<FakeJni::JByteArray> getResponseBodyBytes() {
        auto arr = std::make_shared<FakeJni::JByteArray>((FakeJni::JInt)body.size());
        if (!body.empty()) {
            std::memcpy(arr->getArray(), body.data(), body.size());
        }
        return arr;
    }
};

class NetworkObserver : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/xbox/httpclient/NetworkObserver")
    static void Initialize(std::shared_ptr<FakeJni::JObject> /*context*/) {}
};

class HttpClientWebSocket : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("com/xbox/httpclient/HttpClientWebSocket")
    HttpClientWebSocket() = default;
    void setHttpHeader(std::shared_ptr<FakeJni::JString>, std::shared_ptr<FakeJni::JString>) {}
    FakeJni::JBoolean connect(std::shared_ptr<FakeJni::JString> /*url*/) { return false; }
    FakeJni::JBoolean send(std::shared_ptr<FakeJni::JString> /*msg*/) { return false; }
    FakeJni::JBoolean sendBinary(std::shared_ptr<FakeJni::JObject> /*byteBuffer*/) { return false; }
    void setPingInterval(FakeJni::JInt /*intervalMs*/) {}
    void disconnect(FakeJni::JInt /*closeStatus*/) {}
};
