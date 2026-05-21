#include "xbox_httpclient.h"

#include <mcpelauncher/linker.h>

#include <curl/curl.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

namespace {

FakeJni::Jvm* g_vm = nullptr;

struct HttpClientNatives {
    using CompletedFn = void (*)(JNIEnv*, jclass, jlong, jobject);
    using FailedFn    = void (*)(JNIEnv*, jclass, jlong, jstring, jboolean);
    CompletedFn OnRequestCompleted = nullptr;
    FailedFn    OnRequestFailed    = nullptr;
    bool        resolved           = false;
};
HttpClientNatives g_natives;
std::once_flag g_natives_once;
std::once_flag g_curl_once;

void resolveNatives() {
    std::call_once(g_natives_once, []() {
        void* h = linker::dlopen("libHttpClient.Android.so", 0);
        if (!h) {
            fprintf(stderr, "[httpclient] dlopen libHttpClient.Android.so FAILED\n");
            return;
        }
        g_natives.OnRequestCompleted = (HttpClientNatives::CompletedFn)linker::dlsym(
            h, "Java_com_xbox_httpclient_HttpClientRequest_OnRequestCompleted");
        g_natives.OnRequestFailed = (HttpClientNatives::FailedFn)linker::dlsym(
            h, "Java_com_xbox_httpclient_HttpClientRequest_OnRequestFailed");
        g_natives.resolved =
            g_natives.OnRequestCompleted != nullptr &&
            g_natives.OnRequestFailed    != nullptr;
        fprintf(stderr, "[httpclient] resolveNatives: OnRequestCompleted=%p OnRequestFailed=%p resolved=%d\n",
                (void*)g_natives.OnRequestCompleted,
                (void*)g_natives.OnRequestFailed,
                g_natives.resolved ? 1 : 0);
    });
}

struct RequestContext {
    std::string url;
    std::string method;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<uint8_t> body;
    int64_t call_handle = 0;
    std::shared_ptr<std::atomic_bool> cancel_flag;
};

size_t curl_write_body(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    size_t n = size * nmemb;
    out->append(ptr, n);
    return n;
}

size_t curl_write_header(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::vector<std::pair<std::string, std::string>>*>(userdata);
    size_t n = size * nmemb;
    std::string line(ptr, n);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    if (line.empty()) return n;
    auto colon = line.find(':');
    if (colon == std::string::npos) return n;
    std::string name = line.substr(0, colon);
    std::string value = line.substr(colon + 1);
    while (!value.empty() && value.front() == ' ') value.erase(value.begin());
    out->emplace_back(std::move(name), std::move(value));
    return n;
}

int curl_xferinfo(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* flag = static_cast<std::atomic_bool*>(userdata);
    return flag && flag->load() ? 1 : 0;
}

void fireFailed(RequestContext* ctx, const std::string& err, bool networkError) {
    if (!g_natives.resolved || !g_vm) {
        fprintf(stderr, "[httpclient] fireFailed but natives not ready (call=0x%llx err=%s)\n",
                (unsigned long long)ctx->call_handle, err.c_str());
        return;
    }
    try {
        FakeJni::LocalFrame env(*g_vm);
        auto jErr = std::make_shared<FakeJni::JString>(err.c_str());
        jstring errRef = (jstring)env.getJniEnv().createLocalReference(jErr);
        g_natives.OnRequestFailed(
            (JNIEnv*)&env.getJniEnv(),
            nullptr,
            (jlong)ctx->call_handle,
            errRef,
            (jboolean)(networkError ? 1 : 0));
        fprintf(stderr, "[httpclient] OnRequestFailed fired (call=0x%llx err=%s)\n",
                (unsigned long long)ctx->call_handle, err.c_str());
    } catch (const std::exception& e) {
        fprintf(stderr, "[httpclient] fireFailed exception: %s\n", e.what());
    } catch (...) {
        fprintf(stderr, "[httpclient] fireFailed unknown exception\n");
    }
}

void fireCompleted(RequestContext* ctx, int status,
                   const std::vector<std::pair<std::string, std::string>>& hdrs,
                   const std::string& body) {
    if (!g_natives.resolved || !g_vm) {
        fprintf(stderr, "[httpclient] fireCompleted but natives not ready (call=0x%llx)\n",
                (unsigned long long)ctx->call_handle);
        return;
    }
    try {
        FakeJni::LocalFrame env(*g_vm);
        auto response = std::make_shared<HttpClientResponse>();
        response->status_code = status;
        response->headers = hdrs;
        if (!body.empty()) {
            response->body.assign(
                (const uint8_t*)body.data(),
                (const uint8_t*)body.data() + body.size());
        }
        jobject responseRef = env.getJniEnv().createLocalReference(response);
        g_natives.OnRequestCompleted(
            (JNIEnv*)&env.getJniEnv(),
            nullptr,
            (jlong)ctx->call_handle,
            responseRef);
        fprintf(stderr, "[httpclient] OnRequestCompleted fired (call=0x%llx status=%d body=%zu hdrs=%zu)\n",
                (unsigned long long)ctx->call_handle,
                status, body.size(), hdrs.size());
    } catch (const std::exception& e) {
        fprintf(stderr, "[httpclient] fireCompleted exception: %s\n", e.what());
    } catch (...) {
        fprintf(stderr, "[httpclient] fireCompleted unknown exception\n");
    }
}

void runRequest(RequestContext* ctx) {
    std::call_once(g_curl_once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });

    try {
        CURL* curl = curl_easy_init();
        if (!curl) {
            fireFailed(ctx, "curl_easy_init failed", true);
            delete ctx;
            return;
        }

        curl_easy_setopt(curl, CURLOPT_URL, ctx->url.c_str());
        if (!ctx->method.empty())
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, ctx->method.c_str());
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 60000L);

        curl_slist* hdr_list = nullptr;
        for (auto& kv : ctx->headers) {
            std::string line = kv.first + ": " + kv.second;
            hdr_list = curl_slist_append(hdr_list, line.c_str());
        }
        if (hdr_list)
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdr_list);

        if (!ctx->body.empty()) {
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                             (curl_off_t)ctx->body.size());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, ctx->body.data());
        } else if (ctx->method == "POST" || ctx->method == "PUT" || ctx->method == "PATCH") {
            // Empty-body POST/PUT/PATCH: MS telemetry (and many strict servers)
            // reject these with 411 Length Required unless Content-Length: 0 is
            // explicit. Force libcurl to send an explicit zero-length body.
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)0);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, "");
        }

        std::string body_out;
        std::vector<std::pair<std::string, std::string>> headers_out;
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &curl_write_body);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body_out);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &curl_write_header);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &headers_out);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &curl_xferinfo);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, ctx->cancel_flag.get());

        CURLcode rc = curl_easy_perform(curl);

        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

        if (rc == CURLE_OK) {
            fireCompleted(ctx, (int)status, headers_out, body_out);
        } else if (rc == CURLE_ABORTED_BY_CALLBACK) {
            fireFailed(ctx, "cancelled", false);
        } else {
            fireFailed(ctx, curl_easy_strerror(rc), true);
        }

        curl_slist_free_all(hdr_list);
        curl_easy_cleanup(curl);
    } catch (const std::exception& e) {
        fireFailed(ctx, std::string("worker exception: ") + e.what(), true);
    } catch (...) {
        fireFailed(ctx, "worker unknown exception", true);
    }
    delete ctx;
}

} // namespace

namespace xboxhttp {

void setVm(FakeJni::Jvm* vm) {
    g_vm = vm;
    fprintf(stderr, "[httpclient] setVm vm=%p\n", (void*)vm);
}

void launchAsync(HttpClientRequest* self, FakeJni::JLong handle) {
    self->call_handle = handle;
    resolveNatives();

    auto* ctx = new RequestContext{};
    ctx->url = self->url;
    ctx->method = self->method.empty() ? std::string("GET") : self->method;
    ctx->headers = self->headers;
    ctx->body = self->body;
    ctx->call_handle = handle;
    ctx->cancel_flag = self->cancel_flag;

    fprintf(stderr, "[httpclient] launchAsync call=0x%llx %s %s headers=%zu body=%zu\n",
            (unsigned long long)handle,
            ctx->method.c_str(), ctx->url.c_str(),
            ctx->headers.size(), ctx->body.size());

    std::thread(&runRequest, ctx).detach();
}

} // namespace xboxhttp
