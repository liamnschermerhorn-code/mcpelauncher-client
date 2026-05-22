// XAL platform handler stubs for Bedrock 1.20+
//
// Bedrock embeds Microsoft's XAL (Xbox Authentication Library) statically.
// At startup it calls XalTryAddDefaultUserSilentlyAsync, which causes XAL
// to ask the PLATFORM (us) to read stored credentials via callbacks we're
// supposed to register via XalPlatformStorageSetEventHandlers and similar.
// If we never register handlers, XAL waits forever for the platform to
// respond, and the game thread busy-polls on the async operation status
// (libminecraftpe+0x10cad964 — confirmed via thread sampling).
//
// We don't have XAL headers (proprietary). The signatures here were
// reverse-engineered from libminecraftpe.so by demangling the
// `_ZN3Xal*OperationResult*` exports and from disassembling
// XalPlatformStorageSetEventHandlers / *ReadComplete prologues.
//
// Strategy: register handlers that IMMEDIATELY complete with "no data"
// for storage and "cancelled" for web. That makes silent sign-in fail
// fast → Bedrock proceeds to interactive sign-in UI (or offline path).

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <log.h>
#include <mcpelauncher/linker.h>

#include "xal_platform.h"

namespace {

// ---- Deduced types (opaque) ----
struct XalPlatformOperationToken;
using HRESULT = int32_t;
using XalPlatformOperationResult = int32_t;

// XalPlatformOperationResult enum guesses (these are documented for AGDK):
//   0 = Success
//   1 = Canceled
//   2 = TimedOut
//   3 = Failure
//   4 = NotImplemented
// We'll try 0 (Success) for storage Read with empty data — that signals
// "you read it, there was nothing stored" which lets sign-in fall through.
constexpr XalPlatformOperationResult kResultSuccess = 0;
constexpr XalPlatformOperationResult kResultCanceled = 1;

// Handler signatures (from HandlerInfo template params in mangled symbols)
using StorageWriteHandler = void (*)(void* ctx, uint32_t, XalPlatformOperationToken*, const char* key, size_t sz, const void* data);
using StorageReadHandler  = void (*)(void* ctx, uint32_t, XalPlatformOperationToken*, const char* key);
using StorageClearHandler = void (*)(void* ctx, uint32_t, XalPlatformOperationToken*);

// Confirmed via XalPlatformStorageSetEventHandlers disasm: it reads ptrs from
// offsets 0, 8, 16 of the struct. Order matches Xal::Storage ctor's
// HandlerInfo<...> template params: write, read, clear.
struct XalPlatformStorageEventHandlers {
    StorageWriteHandler onWrite;
    StorageReadHandler  onRead;
    StorageClearHandler onClear;
};

// Web handler signature (from WebViewClientOperation ctor mangling)
using WebShowUrlHandler = void (*)(void* ctx, uint32_t, XalPlatformOperationToken*,
                                   const char* url, const char* redirectUrl,
                                   uint32_t showUrlType, uint32_t headerCount,
                                   const void* /*XalHttpHeader**/ headers);
using WebFinishUrlHandler = void (*)(void* ctx, uint32_t, XalPlatformOperationToken*);

// RemoteConnect handlers (from ExternalRemoteView ctor mangling)
using RemoteConnectShowPromptHandler = void (*)(void* ctx, uint32_t, XalPlatformOperationToken*,
                                                 const char* code, const char* url);
using RemoteConnectCancelPromptHandler = void (*)(void* ctx, uint32_t, XalPlatformOperationToken*);

// Crypto callbacks (from CallbackBaseInfo template mangling).
// Note: callbacks return XalPlatformOperationResult (not void).
struct XalUuid { uint8_t data[16]; };
using CryptoGenerateUuidCallback = XalPlatformOperationResult (*)(void* ctx, XalUuid* outUuid);
using CryptoGenerateRandomCallback = XalPlatformOperationResult (*)(void* ctx, size_t size, uint8_t* outBytes);

// DateTime callbacks
struct XalTimestampComponents {
    int32_t year, month, day, hour, minute, second, millisecond;
};
using DateTimeGetNowCallback = XalPlatformOperationResult (*)(void* ctx, int64_t* outSecondsSinceEpoch, uint32_t* outFractionalMicros);
using DateTimeComponentsToTimeCallback = XalPlatformOperationResult (*)(void* ctx, const XalTimestampComponents* in, int64_t* outSecondsSinceEpoch);
using DateTimeTimeToComponentsCallback = XalPlatformOperationResult (*)(void* ctx, int64_t secondsSinceEpoch, XalTimestampComponents* outComponents);

// Resolved by dlsym after libminecraftpe attaches
using StorageSetFn       = HRESULT (*)(void*, const XalPlatformStorageEventHandlers*);
using StorageClearSetFn  = HRESULT (*)();
using StorageReadCompFn  = HRESULT (*)(XalPlatformOperationToken*, XalPlatformOperationResult, size_t, const void*);
using StorageWriteCompFn = HRESULT (*)(XalPlatformOperationToken*, XalPlatformOperationResult);
using StorageClearCompFn = HRESULT (*)(XalPlatformOperationToken*, XalPlatformOperationResult);
using WebSetFn           = HRESULT (*)(void*, WebShowUrlHandler, WebFinishUrlHandler);
using WebClearSetFn      = HRESULT (*)();
using WebShowCompFn      = HRESULT (*)(XalPlatformOperationToken*, XalPlatformOperationResult, const char*);

StorageSetFn       gSetStorage = nullptr;
StorageClearSetFn  gClearStorage = nullptr;
StorageReadCompFn  gReadComplete = nullptr;
StorageWriteCompFn gWriteComplete = nullptr;
StorageClearCompFn gClearComplete = nullptr;
WebSetFn           gSetWeb = nullptr;
WebClearSetFn      gClearWebSet = nullptr;
WebShowCompFn      gWebShowComplete = nullptr;

using RemoteConnectSetFn = HRESULT (*)(void*, RemoteConnectShowPromptHandler, RemoteConnectCancelPromptHandler);
using RemoteConnectCancelFn = HRESULT (*)(XalPlatformOperationToken*);

// Crypto + DateTime take a STRUCT POINTER as single arg (confirmed via
// disasm of XalPlatformCryptoSetCallbacks — only reads from x0/[x0+8]).
struct XalPlatformCryptoCallbacks {
    CryptoGenerateUuidCallback onGenerateUuid;
    CryptoGenerateRandomCallback onGenerateRandom;
};
struct XalPlatformDateTimeCallbacks {
    DateTimeGetNowCallback onGetNow;
    DateTimeComponentsToTimeCallback onComponentsToTime;
    DateTimeTimeToComponentsCallback onTimeToComponents;
};
using CryptoSetFn = HRESULT (*)(const XalPlatformCryptoCallbacks*);
using DateTimeSetFn = HRESULT (*)(const XalPlatformDateTimeCallbacks*);

RemoteConnectSetFn  gSetRemote = nullptr;
CryptoSetFn         gSetCrypto = nullptr;
DateTimeSetFn       gSetDateTime = nullptr;

// Our handlers — respond immediately so XAL never blocks waiting on us.

void onStorageRead(void* ctx, uint32_t flags, XalPlatformOperationToken* tok, const char* key) {
    static int n = 0;
    if (n++ < 8)
        Log::info("XalStub", "storage read key=%s -> success(empty)", key ? key : "(null)");
    if (gReadComplete)
        gReadComplete(tok, kResultSuccess, 0, nullptr);
}

void onStorageWrite(void* ctx, uint32_t flags, XalPlatformOperationToken* tok,
                    const char* key, size_t sz, const void* data) {
    static int n = 0;
    if (n++ < 8)
        Log::info("XalStub", "storage write key=%s sz=%zu -> success", key ? key : "(null)", sz);
    if (gWriteComplete)
        gWriteComplete(tok, kResultSuccess);
}

void onStorageClear(void* ctx, uint32_t flags, XalPlatformOperationToken* tok) {
    static int n = 0;
    if (n++ < 8)
        Log::info("XalStub", "storage clear -> success");
    if (gClearComplete)
        gClearComplete(tok, kResultSuccess);
}

void onWebShowUrl(void* ctx, uint32_t flags, XalPlatformOperationToken* tok,
                  const char* url, const char* redirect, uint32_t showType,
                  uint32_t headerCount, const void* headers) {
    static int n = 0;
    if (n++ < 8)
        Log::info("XalStub", "web showUrl url=%s -> canceled", url ? url : "(null)");
    if (gWebShowComplete)
        gWebShowComplete(tok, kResultCanceled, nullptr);
}

void onWebFinishUrl(void* ctx, uint32_t flags, XalPlatformOperationToken* tok) {
    Log::info("XalStub", "web finishUrl (no-op)");
}

// RemoteConnect: immediately cancel the prompt so XAL gives up
void onRemoteShowPrompt(void* ctx, uint32_t flags, XalPlatformOperationToken* tok,
                        const char* code, const char* url) {
    static int n = 0;
    if (n++ < 4)
        Log::info("XalStub", "remote showPrompt code=%s url=%s -> ignored",
                  code ? code : "(null)", url ? url : "(null)");
    // No complete fn for remote in stable interface — let it timeout
}

void onRemoteCancelPrompt(void* ctx, uint32_t flags, XalPlatformOperationToken* tok) {
    Log::info("XalStub", "remote cancelPrompt (no-op)");
}

// Crypto: real RNG-ish output. We must return Success or XAL retries.
static uint64_t cryptoCounter = 1;

XalPlatformOperationResult onGenerateUuid(void* ctx, XalUuid* outUuid) {
    if (outUuid) {
        // Fill with monotonic counter + random-looking pattern
        uint64_t a = ++cryptoCounter ^ 0x9E3779B97F4A7C15ULL;
        uint64_t b = cryptoCounter * 0xBF58476D1CE4E5B9ULL;
        memcpy(&outUuid->data[0], &a, 8);
        memcpy(&outUuid->data[8], &b, 8);
    }
    return kResultSuccess;
}

XalPlatformOperationResult onGenerateRandom(void* ctx, size_t size, uint8_t* outBytes) {
    if (outBytes && size > 0) {
        for (size_t i = 0; i < size; i++) {
            outBytes[i] = (uint8_t)((++cryptoCounter ^ (i * 17 + 31)) & 0xFF);
        }
    }
    return kResultSuccess;
}

// DateTime: return Unix epoch seconds via macOS time
XalPlatformOperationResult onDateTimeGetNow(void* ctx, int64_t* outSec, uint32_t* outMicros) {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    if (outSec)
        *outSec = std::chrono::duration_cast<std::chrono::seconds>(now).count();
    if (outMicros)
        *outMicros = (uint32_t)(std::chrono::duration_cast<std::chrono::microseconds>(now).count() % 1000000);
    return kResultSuccess;
}

XalPlatformOperationResult onDateTimeComponentsToTime(void* ctx, const XalTimestampComponents* in, int64_t* outSec) {
    // Not used in silent sign-in path; return 0
    if (outSec) *outSec = 0;
    return kResultSuccess;
}

XalPlatformOperationResult onDateTimeTimeToComponents(void* ctx, int64_t sec, XalTimestampComponents* out) {
    if (out) memset(out, 0, sizeof(*out));
    return kResultSuccess;
}

} // namespace

namespace xal_platform {

void registerStubs() {
    void* h = linker::dlopen("libminecraftpe.so", 0);
    if (!h) {
        Log::warn("XalStub", "libminecraftpe handle null");
        return;
    }
    gSetStorage      = (StorageSetFn)      linker::dlsym(h, "XalPlatformStorageSetEventHandlers");
    gClearStorage    = (StorageClearSetFn) linker::dlsym(h, "XalPlatformStorageClearEventHandlers");
    gReadComplete    = (StorageReadCompFn) linker::dlsym(h, "XalPlatformStorageReadComplete");
    gWriteComplete   = (StorageWriteCompFn)linker::dlsym(h, "XalPlatformStorageWriteComplete");
    gClearComplete   = (StorageClearCompFn)linker::dlsym(h, "XalPlatformStorageClearComplete");
    gSetWeb          = (WebSetFn)          linker::dlsym(h, "XalPlatformWebSetEventHandler");
    gClearWebSet     = (WebClearSetFn)     linker::dlsym(h, "XalPlatformWebClearEventHandler");
    gWebShowComplete = (WebShowCompFn)     linker::dlsym(h, "XalPlatformWebShowUrlComplete");

    Log::info("XalStub", "resolved: storageSet=%p readDone=%p writeDone=%p clearDone=%p webSet=%p webShowDone=%p",
              (void*)gSetStorage, (void*)gReadComplete, (void*)gWriteComplete,
              (void*)gClearComplete, (void*)gSetWeb, (void*)gWebShowComplete);

    if (gSetStorage) {
        XalPlatformStorageEventHandlers handlers{
            &onStorageWrite,
            &onStorageRead,
            &onStorageClear,
        };
        HRESULT hr = gSetStorage(nullptr, &handlers);
        Log::info("XalStub", "SetStorageEventHandlers -> 0x%x", (unsigned)hr);
    } else {
        Log::warn("XalStub", "XalPlatformStorageSetEventHandlers not found");
    }

    if (gSetWeb) {
        HRESULT hr = gSetWeb(nullptr, &onWebShowUrl, &onWebFinishUrl);
        Log::info("XalStub", "SetWebEventHandler -> 0x%x", (unsigned)hr);
    } else {
        Log::warn("XalStub", "XalPlatformWebSetEventHandler not found");
    }

    gSetRemote   = (RemoteConnectSetFn) linker::dlsym(h, "XalPlatformRemoteConnectSetEventHandlers");
    gSetCrypto   = (CryptoSetFn)        linker::dlsym(h, "XalPlatformCryptoSetCallbacks");
    gSetDateTime = (DateTimeSetFn)      linker::dlsym(h, "XalPlatformDateTimeSetCallbacks");
    Log::info("XalStub", "resolved: remoteSet=%p cryptoSet=%p dateTimeSet=%p",
              (void*)gSetRemote, (void*)gSetCrypto, (void*)gSetDateTime);

    if (gSetRemote) {
        HRESULT hr = gSetRemote(nullptr, &onRemoteShowPrompt, &onRemoteCancelPrompt);
        Log::info("XalStub", "SetRemoteConnectEventHandlers -> 0x%x", (unsigned)hr);
    }
    if (gSetCrypto) {
        static XalPlatformCryptoCallbacks cryptoCbs{&onGenerateUuid, &onGenerateRandom};
        HRESULT hr = gSetCrypto(&cryptoCbs);
        Log::info("XalStub", "SetCryptoCallbacks -> 0x%x", (unsigned)hr);
    }
    if (gSetDateTime) {
        static XalPlatformDateTimeCallbacks dateCbs{
            &onDateTimeGetNow,
            &onDateTimeComponentsToTime,
            &onDateTimeTimeToComponents
        };
        HRESULT hr = gSetDateTime(&dateCbs);
        Log::info("XalStub", "SetDateTimeCallbacks -> 0x%x", (unsigned)hr);
    }
}

} // namespace xal_platform
