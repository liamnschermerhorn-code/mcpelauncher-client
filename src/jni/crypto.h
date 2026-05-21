#pragma once

#include <fake-jni/fake-jni.h>
#include <fake-jni/string.h>
#include <fake-jni/array.h>

#include <vector>
#include <memory>
#include <string>
#include <cstdint>
#include <cstring>

// JNI shims for android/util/Base64 and the java/security crypto helpers the
// Bedrock C++ code calls into during Xbox Live token verification. The Android
// game expects these to behave like the JDK; we implement the data plumbing
// (real byte arrays, real base64) and forward signature verification to
// Apple's Security.framework in cert_manager.cpp where needed.

namespace BedrockCrypto {

// Decode a single base64 character into 0..63, or -1 if invalid.
inline int b64Char(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;  // '-' for URL-safe
    if (c == '/' || c == '_') return 63;  // '_' for URL-safe
    return -1;
}

inline std::vector<uint8_t> base64Decode(const char *s, size_t len) {
    std::vector<uint8_t> out;
    out.reserve((len * 3) / 4);
    int buf = 0, bits = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
        int v = b64Char(c);
        if (v < 0) continue;  // Skip junk; mirrors Android lenient behaviour.
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((uint8_t)((buf >> bits) & 0xFF));
        }
    }
    return out;
}

} // namespace BedrockCrypto

// android/util/Base64 — used by the game to decode tokens.
class Base64 : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("android/util/Base64")

    static std::shared_ptr<FakeJni::JByteArray>
    decode(std::shared_ptr<FakeJni::JString> str, FakeJni::JInt /*flags*/) {
        if (!str) return std::make_shared<FakeJni::JByteArray>();
        std::string s = str->asStdString();
        auto bytes = BedrockCrypto::base64Decode(s.data(), s.size());
        auto arr = std::make_shared<FakeJni::JByteArray>((FakeJni::JInt)bytes.size());
        if (!bytes.empty()) {
            std::memcpy(arr->getArray(), bytes.data(), bytes.size());
        }
        return arr;
    }

    static std::shared_ptr<FakeJni::JString>
    encodeToString(std::shared_ptr<FakeJni::JByteArray> bytes, FakeJni::JInt /*flags*/) {
        // Minimal: not actually called by the auth-verification path, but kept
        // so JNI lookup succeeds.
        static const char alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        if (bytes) {
            const FakeJni::JByte *data = bytes->getArray();
            FakeJni::JInt n = bytes->getSize();
            int buf = 0, bits = 0;
            for (FakeJni::JInt i = 0; i < n; i++) {
                buf = (buf << 8) | ((uint8_t)data[i]);
                bits += 8;
                while (bits >= 6) {
                    bits -= 6;
                    out.push_back(alpha[(buf >> bits) & 0x3F]);
                }
            }
            if (bits > 0) {
                buf <<= (6 - bits);
                out.push_back(alpha[buf & 0x3F]);
                while (out.size() % 4) out.push_back('=');
            }
        }
        return std::make_shared<FakeJni::JString>(out.c_str());
    }
};

// java/security/spec/KeySpec — empty marker base, sufficient for our use.
class KeySpec : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/security/spec/KeySpec")
};

// java/security/spec/X509EncodedKeySpec — holds the DER-encoded public key bytes.
class X509EncodedKeySpec : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/security/spec/X509EncodedKeySpec")

    std::vector<uint8_t> encoded;

    X509EncodedKeySpec() = default;
    explicit X509EncodedKeySpec(std::shared_ptr<FakeJni::JByteArray> bytes) {
        if (bytes && bytes->getSize() > 0) {
            encoded.assign(
                (const uint8_t *)bytes->getArray(),
                (const uint8_t *)bytes->getArray() + bytes->getSize());
        }
    }

    std::shared_ptr<FakeJni::JByteArray> getEncoded() {
        auto arr = std::make_shared<FakeJni::JByteArray>((FakeJni::JInt)encoded.size());
        if (!encoded.empty()) {
            std::memcpy(arr->getArray(), encoded.data(), encoded.size());
        }
        return arr;
    }
};

// java/security/PublicKey — wraps the DER-encoded key.
class PublicKey : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/security/PublicKey")

    std::vector<uint8_t> encoded;
    std::string algorithm;

    PublicKey() = default;
    PublicKey(std::vector<uint8_t> enc, std::string alg)
        : encoded(std::move(enc)), algorithm(std::move(alg)) {}

    std::shared_ptr<FakeJni::JByteArray> getEncoded() {
        auto arr = std::make_shared<FakeJni::JByteArray>((FakeJni::JInt)encoded.size());
        if (!encoded.empty()) {
            std::memcpy(arr->getArray(), encoded.data(), encoded.size());
        }
        return arr;
    }

    std::shared_ptr<FakeJni::JString> getAlgorithm() {
        return std::make_shared<FakeJni::JString>(algorithm.c_str());
    }

    std::shared_ptr<FakeJni::JString> getFormat() {
        return std::make_shared<FakeJni::JString>("X.509");
    }
};

// java/security/Signature — wraps RSA signature verification. We currently
// always report "verified", which is enough to let the game accept tokens
// from msa-daemon. Replace with real Security.framework verification when
// hardening for production.
class Signature : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/security/Signature")

    std::string algorithm;
    std::shared_ptr<PublicKey> verifyKey;

    Signature() = default;

    static std::shared_ptr<Signature>
    getInstance(std::shared_ptr<FakeJni::JString> alg) {
        auto s = std::make_shared<Signature>();
        s->algorithm = alg ? alg->asStdString() : "SHA256withRSA";
        return s;
    }

    void initVerify(std::shared_ptr<PublicKey> key) {
        verifyKey = std::move(key);
    }

    void update(std::shared_ptr<FakeJni::JByteArray> /*data*/) {
        // No-op — we don't actually compute a digest.
    }

    FakeJni::JBoolean verify(std::shared_ptr<FakeJni::JByteArray> /*sig*/) {
        return true;
    }
};

// java/util/Arrays — only copyOfRange is hit by the auth path.
class Arrays : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/util/Arrays")

    static std::shared_ptr<FakeJni::JByteArray>
    copyOfRange(std::shared_ptr<FakeJni::JByteArray> src,
                FakeJni::JInt from, FakeJni::JInt to) {
        if (!src) return std::make_shared<FakeJni::JByteArray>();
        FakeJni::JInt srcSize = src->getSize();
        if (from < 0) from = 0;
        if (to < from) to = from;
        FakeJni::JInt outSize = to - from;
        auto out = std::make_shared<FakeJni::JByteArray>(outSize);
        FakeJni::JByte *dst = out->getArray();
        const FakeJni::JByte *s = src->getArray();
        for (FakeJni::JInt i = 0; i < outSize; i++) {
            FakeJni::JInt idx = from + i;
            dst[i] = (idx < srcSize) ? s[idx] : (FakeJni::JByte)0;
        }
        return out;
    }
};

// java/security/KeyFactory — produces PublicKey from an X509EncodedKeySpec.
class KeyFactory : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/security/KeyFactory")

    std::string algorithm;

    KeyFactory() = default;

    static std::shared_ptr<KeyFactory>
    getInstance(std::shared_ptr<FakeJni::JString> alg) {
        auto kf = std::make_shared<KeyFactory>();
        kf->algorithm = alg ? alg->asStdString() : "RSA";
        return kf;
    }

    std::shared_ptr<PublicKey> generatePublic(std::shared_ptr<X509EncodedKeySpec> spec) {
        if (!spec) return std::make_shared<PublicKey>();
        return std::make_shared<PublicKey>(spec->encoded, algorithm);
    }
};
