#include <cstdio>
#include <cstring>
#include <cerrno>
#include <cstdint>
#include <FileUtil.h>
#include <sys/types.h>
#include <log.h>
#include <android/compat.h>
#include "fake_assetmanager.h"

// libminecraftpe was compiled against Android bionic NDK headers and assumes
// the bionic dirent layout for any directory-iteration data it touches.
// FakeAssetManager used to use the native macOS dirent — that's a documented
// layout mismatch (bionic has d_name[256] inline at a fixed offset; macOS
// has d_name[1024] at a different offset). Forward to libc-shim's bionic-
// compatible opendir/readdir to make the data match.
namespace shim {
    namespace bionic {
        struct dirent {
            uint64_t d_ino;
            int64_t d_off;
            unsigned short d_reclen;
            unsigned char d_type;
            char d_name[256];
        };
        struct DIR;
    }
    bionic::DIR *opendir(const char *name);
    void closedir(bionic::DIR *dir);
    bionic::dirent *readdir(bionic::DIR *dir);
    void rewinddir(bionic::DIR *dir);
}

struct AAsset {
    std::string buffer;
    size_t offset = 0;
};
struct AAssetDir {
    shim::bionic::DIR *dir;
    shim::bionic::dirent *ent;
};

FakeAssetManager::FakeAssetManager(std::string rootDir) {
    if (!rootDir.empty() && *rootDir.rbegin() != '/')
        rootDir += '/';
    this->rootDir = std::move(rootDir);
}

namespace fake_assetmanager {

AAsset *AAssetManager_open(FakeAssetManager *amgr, const char* filename, int mode) {
    std::string fullPath = amgr->rootDir + filename;

    std::string content;
    if (!FileUtil::readFile(fullPath, content))
        return nullptr;

    auto ret = new AAsset;
    ret->buffer = content;
    return ret;
}

AAssetDir *AAssetManager_openDir(FakeAssetManager *amgr, const char *dirname) {
    std::string fullPath = amgr->rootDir + dirname;
#ifndef NDEBUG
    Log::trace("AAssetManager", "AAssetManager_openDir %s\n", fullPath.c_str());
#endif

    shim::bionic::DIR *d = shim::opendir(fullPath.c_str());
    if (!d)
        return nullptr;

    auto ret = new AAssetDir;
    ret->dir = d;
    ret->ent = nullptr;
    return ret;
}

void AAsset_close(AAsset *asset) {
    delete asset;
}

int AAsset_isAllocated(AAsset *asset) {
    return true;
}

int AAsset_read(AAsset *asset, void* buf, size_t count) {
    if (asset->offset > asset->buffer.size())
        return 0;
    count = std::min(count, asset->buffer.size() - asset->offset);
    memcpy(buf, &asset->buffer[asset->offset], count);
    asset->offset += count;
    return (int) count;
}

off64_t AAsset_seek64(AAsset *asset, off64_t offset, int whence) {
    size_t newOffset = 0;
    if (whence == SEEK_SET) {
        newOffset = (size_t) offset;
    } else if (whence == SEEK_CUR) {
        newOffset = (size_t) (asset->offset + offset);
    } else if (whence == SEEK_END) {
        newOffset = asset->buffer.size() - offset;
    }
    if ((ssize_t) newOffset < 0)
        return -EINVAL;
    asset->offset = newOffset;
    return (off64_t) newOffset;
}

off_t AAsset_seek(AAsset *asset, off_t offset, int whence) {
    return (off_t) AAsset_seek64(asset, offset, whence);
}

off64_t AAsset_getLength64(AAsset *asset) {
    return (off64_t) asset->buffer.size();
}

off_t AAsset_getLength(AAsset *asset) {
    return (off_t) asset->buffer.size();
}

off64_t AAsset_getRemainingLength64(AAsset *asset) {
    return (off64_t) (asset->buffer.size() - asset->offset);
}

off_t AAsset_getRemainingLength(AAsset *asset) {
    return (off_t) (asset->buffer.size() - asset->offset);
}

const void *AAsset_getBuffer(AAsset *asset) {
    return asset->buffer.c_str();
}

void AAssetDir_close(AAssetDir *assetDir) {
    if (!assetDir) return;
    shim::closedir(assetDir->dir);
    delete assetDir;
}


void AAssetDir_rewind(AAssetDir *assetDir) {
    if (assetDir) shim::rewinddir(assetDir->dir);
}

const char *AAssetDir_getNextFileName(AAssetDir *assetDir) {
    if (!assetDir)
        return nullptr;
    // Skip . and .. entries (Android AAssetDir doesn't return them)
    while ((assetDir->ent = shim::readdir(assetDir->dir)) != nullptr) {
        const char *name = assetDir->ent->d_name;
        if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
            continue;
        fprintf(stderr, "[fake-asset] getNextFileName -> %s (ent=%p)\n",
                name, (void*)assetDir->ent);
        return name;
    }
    return nullptr;
}

}

void FakeAssetManager::initHybrisHooks(std::unordered_map<std::string, void*> &syms) {
    using namespace fake_assetmanager;
    syms["AAssetManager_open"] = (void *) AAssetManager_open;
    syms["AAssetManager_openDir"] = (void *) AAssetManager_openDir;
    syms["AAsset_close"] = (void *) AAsset_close;
    syms["AAsset_isAllocated"] = (void *) AAsset_isAllocated;
    syms["AAsset_read"] = (void *) AAsset_read;
    syms["AAsset_seek64"] = (void *) AAsset_seek64;
    syms["AAsset_seek"] = (void *) AAsset_seek;
    syms["AAsset_getLength64"] = (void *) AAsset_getLength64;
    syms["AAsset_getLength"] = (void *) AAsset_getLength;
    syms["AAsset_getRemainingLength64"] = (void *) AAsset_getRemainingLength64;
    syms["AAsset_getRemainingLength"] = (void *) AAsset_getRemainingLength;
    syms["AAsset_getBuffer"] = (void *) AAsset_getBuffer;
    syms["AAssetDir_close"] = (void *) AAssetDir_close;
    syms["AAssetDir_rewind"] = (void *) AAssetDir_rewind;
    syms["AAssetDir_getNextFileName"] = (void *) AAssetDir_getNextFileName;
}