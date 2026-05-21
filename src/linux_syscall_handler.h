#pragma once

#ifdef __APPLE__
#ifdef __aarch64__

/* Installs a Mach exception handler as fallback and patches SVC #0 instructions
   in the loaded game binary to redirect through a fast inline trampoline.

   The game's ARM64 binary (libminecraftpe.so) contains ~519 SVC #0 instructions
   from Bionic's statically-linked libc stubs. On Linux ARM64, SVC #0 triggers a
   syscall with the number in x8. On macOS ARM64, the kernel uses SVC #0x80 with
   the number in x16, so SVC #0 either fails or executes the wrong syscall.

   installLinuxSyscallHandler() sets up the Mach exception port as a fallback.
   patchSVCInstructions() scans the loaded library and replaces SVC #0 with BL
   to a trampoline that reads x8, dispatches via handleLinuxSyscall, and returns. */

void installLinuxSyscallHandler();

/* Patch all SVC #0 instructions in the loaded game library.
   Must be called after the library is loaded (linker::dlopen).
   handle = the linker handle returned by MinecraftUtils::loadMinecraftLib(). */
void patchSVCInstructions(void *handle);

#endif // __aarch64__
#endif // __APPLE__
