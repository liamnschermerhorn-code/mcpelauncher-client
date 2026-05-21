#include "core_patches.h"

#include <log.h>
#include <mcpelauncher/linker.h>
#include <mcpelauncher/patch_utils.h>

std::shared_ptr<GameWindow> CorePatches::currentGameWindow;

void CorePatches::install(void *handle) {
    void* vtaSym = linker::dlsym(handle, "_ZTV21AppPlatform_android23");
    if (!vtaSym) {
        Log::warn("CorePatches", "AppPlatform_android23 vtable not found (stripped in this version), skipping vtable patches");
        return;
    }
    void** vta = &((void**) vtaSym)[2];
    PatchUtils::VtableReplaceHelper vtr (handle, vta, vta);
    vtr.replace("_ZN11AppPlatform16hideMousePointerEv", +[]() {
        currentGameWindow->setCursorDisabled(true);
    });
    vtr.replace("_ZN11AppPlatform16showMousePointerEv", +[]() {
        currentGameWindow->setCursorDisabled(false);
    });
}

void CorePatches::setGameWindow(std::shared_ptr<GameWindow> gameWindow) {
    currentGameWindow = gameWindow;
}