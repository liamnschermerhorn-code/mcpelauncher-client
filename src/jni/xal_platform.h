#pragma once

namespace xal_platform {
    // Register stub XAL platform handlers so Bedrock's silent sign-in
    // fails fast instead of busy-polling forever. Call once after
    // libminecraftpe.so is attached.
    void registerStubs();
}
