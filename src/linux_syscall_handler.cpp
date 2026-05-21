#ifdef __APPLE__
#ifdef __aarch64__

#include "linux_syscall_handler.h"
#include <log.h>
#include <mcpelauncher/linker.h>

#include <mach/mach.h>
#include <mach/mach_port.h>
#include <mach/thread_act.h>
#include <mach/thread_status.h>
#include <mach/task.h>
#include <mach/mach_traps.h>
#include <mach/mach_vm.h>
#include <mach/vm_region.h>
#include <pthread.h>
#include <cerrno>
#include <ctime>
#include <atomic>
#include <unistd.h>
#include <sys/poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/fcntl.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <signal.h>
#include <algorithm>
#include <vector>
#include <libkern/OSCacheControl.h>

// macOS private ulock API
extern "C" int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout_us);
extern "C" int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);

#define UL_COMPARE_AND_WAIT 1
#define ULF_WAKE_ALL        0x00000100
#define ULF_NO_ERRNO        0x01000000

// Linux aarch64 syscall numbers
#define LINUX_SYS_dup              23
#define LINUX_SYS_dup3             24
#define LINUX_SYS_fcntl            25
#define LINUX_SYS_ioctl            29
#define LINUX_SYS_mkdirat          34
#define LINUX_SYS_unlinkat         35
#define LINUX_SYS_renameat         38
#define LINUX_SYS_ftruncate        46
#define LINUX_SYS_faccessat        48
#define LINUX_SYS_openat           56
#define LINUX_SYS_close            57
#define LINUX_SYS_pipe2            59
#define LINUX_SYS_lseek            62
#define LINUX_SYS_read             63
#define LINUX_SYS_write            64
#define LINUX_SYS_readv            65
#define LINUX_SYS_writev           66
#define LINUX_SYS_pread64          67
#define LINUX_SYS_pwrite64         68
#define LINUX_SYS_ppoll            73
#define LINUX_SYS_readlinkat       78
#define LINUX_SYS_newfstatat       79
#define LINUX_SYS_fstat            80
#define LINUX_SYS_exit             93
#define LINUX_SYS_exit_group       94
#define LINUX_SYS_futex            98
#define LINUX_SYS_nanosleep       101
#define LINUX_SYS_clock_gettime   113
#define LINUX_SYS_clock_nanosleep 115
#define LINUX_SYS_sched_yield     124
#define LINUX_SYS_tgkill          131
#define LINUX_SYS_sigaltstack     132
#define LINUX_SYS_rt_sigaction    134
#define LINUX_SYS_rt_sigprocmask  135
#define LINUX_SYS_prctl           167
#define LINUX_SYS_getpid          172
#define LINUX_SYS_getuid          174
#define LINUX_SYS_geteuid         175
#define LINUX_SYS_gettid          178
#define LINUX_SYS_brk             214
#define LINUX_SYS_munmap          215
#define LINUX_SYS_mmap            222
#define LINUX_SYS_mprotect        226
#define LINUX_SYS_madvise         233
#define LINUX_SYS_getrandom       278

// Linux futex ops
#define FUTEX_WAIT          0
#define FUTEX_WAKE          1
#define FUTEX_PRIVATE_FLAG  128
#define FUTEX_WAIT_BITSET   9
#define FUTEX_WAKE_BITSET   10

// Linux open flags mapping
#define LINUX_O_RDONLY    0x0000
#define LINUX_O_WRONLY    0x0001
#define LINUX_O_RDWR      0x0002
#define LINUX_O_CREAT     0x0040
#define LINUX_O_EXCL      0x0080
#define LINUX_O_TRUNC     0x0200
#define LINUX_O_APPEND    0x0400
#define LINUX_O_NONBLOCK  0x0800
#define LINUX_O_DIRECTORY 0x10000
#define LINUX_O_CLOEXEC   0x80000
#define LINUX_O_LARGEFILE 0x20000

// Linux mmap prot/flags
#define LINUX_PROT_READ    0x1
#define LINUX_PROT_WRITE   0x2
#define LINUX_PROT_EXEC    0x4
#define LINUX_MAP_SHARED   0x01
#define LINUX_MAP_PRIVATE  0x02
#define LINUX_MAP_FIXED    0x10
#define LINUX_MAP_ANONYMOUS 0x20

// Linux AT_FDCWD
#define LINUX_AT_FDCWD  (-100)

static mach_port_t exceptionPort = MACH_PORT_NULL;
static std::atomic<long long> handledCount{0};
static std::atomic<long long> futexCount{0};
static std::atomic<long long> patchedSyscallCount{0};

// Saved when the SVC patcher enumerates segments. Used by the EXC_BAD_ACCESS
// handler to print PC/LR offsets within libminecraftpe for symbolic lookup.
std::atomic<uint64_t> g_libminecraftpe_load_base{0};

static int translateOpenFlags(int linuxFlags) {
    int flags = linuxFlags & 0x3; // O_RDONLY/WRONLY/RDWR are the same
    if (linuxFlags & LINUX_O_CREAT)     flags |= O_CREAT;
    if (linuxFlags & LINUX_O_EXCL)      flags |= O_EXCL;
    if (linuxFlags & LINUX_O_TRUNC)     flags |= O_TRUNC;
    if (linuxFlags & LINUX_O_APPEND)    flags |= O_APPEND;
    if (linuxFlags & LINUX_O_NONBLOCK)  flags |= O_NONBLOCK;
    if (linuxFlags & LINUX_O_DIRECTORY) flags |= O_DIRECTORY;
    if (linuxFlags & LINUX_O_CLOEXEC)   flags |= O_CLOEXEC;
    return flags;
}

static int translateMmapProt(int linuxProt) {
    int prot = 0;
    if (linuxProt & LINUX_PROT_READ)  prot |= PROT_READ;
    if (linuxProt & LINUX_PROT_WRITE) prot |= PROT_WRITE;
    if (linuxProt & LINUX_PROT_EXEC)  prot |= PROT_EXEC;
    return prot;
}

static int translateMmapFlags(int linuxFlags) {
    int flags = 0;
    if (linuxFlags & LINUX_MAP_SHARED)    flags |= MAP_SHARED;
    if (linuxFlags & LINUX_MAP_PRIVATE)   flags |= MAP_PRIVATE;
    if (linuxFlags & LINUX_MAP_FIXED)     flags |= MAP_FIXED;
    if (linuxFlags & LINUX_MAP_ANONYMOUS) flags |= MAP_ANONYMOUS;
    return flags;
}

static long handleFutex(volatile int *uaddr, int op, int val,
                        const struct timespec *timeout, int *uaddr2, int val3) {
    int base_op = op & ~FUTEX_PRIVATE_FLAG;
    futexCount.fetch_add(1, std::memory_order_relaxed);

    switch (base_op) {
        case FUTEX_WAIT:
        case FUTEX_WAIT_BITSET: {
            if (__atomic_load_n(uaddr, __ATOMIC_ACQUIRE) != val) {
                return -EAGAIN;
            }
            uint32_t timeout_us = 0;
            if (timeout) {
                if (base_op == FUTEX_WAIT) {
                    timeout_us = (uint32_t)(timeout->tv_sec * 1000000ULL +
                                           timeout->tv_nsec / 1000ULL);
                    if (timeout_us == 0) timeout_us = 1;
                } else {
                    struct timespec now;
                    clock_gettime(CLOCK_REALTIME, &now);
                    long long diff_us = (timeout->tv_sec - now.tv_sec) * 1000000LL +
                                       (timeout->tv_nsec - now.tv_nsec) / 1000LL;
                    if (diff_us <= 0) return -ETIMEDOUT;
                    timeout_us = (uint32_t)diff_us;
                }
            }
            int ret = __ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO,
                                   (void *)uaddr, (uint64_t)val, timeout_us);
            if (ret < 0) {
                ret = -ret;
                if (ret == ETIMEDOUT) return -ETIMEDOUT;
                if (ret == EINTR) return -EINTR;
                if (ret == ENOENT) return -EAGAIN;
                return 0; // spurious wakeup
            }
            return 0;
        }
        case FUTEX_WAKE:
        case FUTEX_WAKE_BITSET: {
            if (val <= 0) return 0;
            uint32_t flags = ULF_NO_ERRNO;
            if (val > 1) flags |= ULF_WAKE_ALL;
            int ret = __ulock_wake(UL_COMPARE_AND_WAIT | flags, (void *)uaddr, 0);
            if (ret < 0) return 0; // ENOENT = no waiters
            return val > 1 ? val : 1;
        }
        default:
            return -ENOSYS;
    }
}

// Handle a Linux syscall from the game's ARM64 code.
// Returns the syscall result in Linux convention (negative errno on error).
// This function must use C calling convention — it's called from the asm trampoline.
extern "C" long handleLinuxSyscall(long sysno, long a0, long a1, long a2,
                                    long a3, long a4, long a5) {
    long long total = patchedSyscallCount.fetch_add(1, std::memory_order_relaxed) + 1;
    if (total <= 50) {
        fprintf(stderr, "[syscall-trace] #%lld sysno=%ld a0=0x%lx a1=0x%lx a2=0x%lx a3=0x%lx a4=0x%lx a5=0x%lx\n",
                total, sysno, a0, a1, a2, a3, a4, a5);
    }
    if (total <= 20 || total == 100 || total == 1000 || total == 10000 || total % 100000 == 0) {
        Log::info("SyscallPatch", "Linux syscall %ld (total=%lld, futex=%lld)",
                 sysno, total, futexCount.load(std::memory_order_relaxed));
    }

    switch (sysno) {
        case LINUX_SYS_futex:
            return handleFutex((volatile int *)a0, (int)a1, (int)a2,
                             (const struct timespec *)a3, (int *)a4, (int)a5);

        case LINUX_SYS_gettid: {
            uint64_t tid;
            pthread_threadid_np(NULL, &tid);
            return (long)tid;
        }

        case LINUX_SYS_getpid:
            return (long)getpid();

        case LINUX_SYS_clock_gettime: {
            clockid_t clk = (clockid_t)a0;
            if (a0 == 7) clk = CLOCK_MONOTONIC; // CLOCK_BOOTTIME
            int ret = ::clock_gettime(clk, (struct timespec *)a1);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_nanosleep:
        case LINUX_SYS_clock_nanosleep: {
            struct timespec *req;
            struct timespec *rem;
            if (sysno == LINUX_SYS_nanosleep) {
                req = (struct timespec *)a0;
                rem = (struct timespec *)a1;
            } else {
                req = (struct timespec *)a2;
                rem = (struct timespec *)a3;
            }
            int ret = ::nanosleep(req, rem);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_sched_yield:
            return ::sched_yield() == 0 ? 0 : -errno;

        case LINUX_SYS_getuid:
            return (long)getuid();

        case LINUX_SYS_geteuid:
            return (long)geteuid();

        case LINUX_SYS_getrandom:
            arc4random_buf((void *)a0, (size_t)a1);
            return a1;

        case LINUX_SYS_madvise:
            return 0; // no-op

        case LINUX_SYS_exit:
        case LINUX_SYS_exit_group:
            _exit((int)a0);
            return 0;

        case LINUX_SYS_prctl:
            if (a0 == 15) { // PR_SET_NAME
                pthread_setname_np((const char *)a1);
                return 0;
            }
            return -EINVAL;

        case LINUX_SYS_rt_sigprocmask:
            return 0; // no-op for now

        case LINUX_SYS_rt_sigaction: {
            // rt_sigaction(signum, act, oldact, sigsetsize)
            // Linux and macOS ARM64 signal numbers are the same (1-31).
            // Linux kernel_sigaction on ARM64:
            //   void (*sa_handler)(int);  // offset 0, 8 bytes
            //   unsigned long sa_flags;   // offset 8, 8 bytes
            //   sigset_t sa_mask;         // offset 16, 8 bytes (no sa_restorer on arm64)
            int signum = (int)a0;

            // Linux signal flags that map to macOS
            #define LINUX_SA_NOCLDSTOP  0x00000001
            #define LINUX_SA_NOCLDWAIT  0x00000002
            #define LINUX_SA_SIGINFO    0x00000004
            #define LINUX_SA_ONSTACK    0x08000000
            #define LINUX_SA_RESTART    0x10000000
            #define LINUX_SA_NODEFER    0x40000000
            #define LINUX_SA_RESETHAND  0x80000000

            // Linux kernel_sigaction on ARM64 (SA_RESTORER is defined)
            struct linux_kernel_sigaction {
                uint64_t handler;   // sa_handler/sa_sigaction (offset 0)
                uint64_t flags;     // sa_flags (offset 8, unsigned long)
                uint64_t restorer;  // sa_restorer (offset 16)
                uint64_t mask;      // sa_mask (offset 24, 64-bit sigset)
            };

            struct sigaction mac_act, mac_old;

            if (a1) {
                auto *lact = (const struct linux_kernel_sigaction *)a1;
                memset(&mac_act, 0, sizeof(mac_act));

                // Transfer handler pointer
                mac_act.__sigaction_u.__sa_handler = (void (*)(int))(uintptr_t)lact->handler;

                // Translate flags
                int mac_flags = 0;
                uint64_t lf = lact->flags;
                if (lf & LINUX_SA_NOCLDSTOP) mac_flags |= SA_NOCLDSTOP;
                if (lf & LINUX_SA_NOCLDWAIT) mac_flags |= SA_NOCLDWAIT;
                if (lf & LINUX_SA_SIGINFO)   mac_flags |= SA_SIGINFO;
                if (lf & LINUX_SA_ONSTACK)   mac_flags |= SA_ONSTACK;
                if (lf & LINUX_SA_RESTART)   mac_flags |= SA_RESTART;
                if (lf & LINUX_SA_NODEFER)   mac_flags |= SA_NODEFER;
                if (lf & LINUX_SA_RESETHAND) mac_flags |= SA_RESETHAND;
                mac_act.sa_flags = mac_flags;

                // Copy signal mask (low 32 signals are compatible)
                sigemptyset(&mac_act.sa_mask);
                uint64_t lmask = lact->mask;
                for (int i = 1; i <= 31; i++) {
                    if (lmask & (1ULL << (i - 1)))
                        sigaddset(&mac_act.sa_mask, i);
                }

                static int sa_count = 0;
                sa_count++;
                if (sa_count <= 20) {
                    Log::info("Syscall", "rt_sigaction(sig=%d, handler=%p, flags=0x%llx)",
                             signum, (void*)(uintptr_t)lact->handler, (unsigned long long)lf);
                }
            }

            int ret = ::sigaction(signum, a1 ? &mac_act : nullptr,
                                  a2 ? &mac_old : nullptr);
            if (ret < 0) return -errno;

            if (a2) {
                auto *lold = (struct linux_kernel_sigaction *)a2;
                lold->handler = (uint64_t)(uintptr_t)mac_old.__sigaction_u.__sa_handler;
                uint64_t lf = 0;
                if (mac_old.sa_flags & SA_NOCLDSTOP) lf |= LINUX_SA_NOCLDSTOP;
                if (mac_old.sa_flags & SA_NOCLDWAIT) lf |= LINUX_SA_NOCLDWAIT;
                if (mac_old.sa_flags & SA_SIGINFO)   lf |= LINUX_SA_SIGINFO;
                if (mac_old.sa_flags & SA_ONSTACK)   lf |= LINUX_SA_ONSTACK;
                if (mac_old.sa_flags & SA_RESTART)   lf |= LINUX_SA_RESTART;
                if (mac_old.sa_flags & SA_NODEFER)   lf |= LINUX_SA_NODEFER;
                if (mac_old.sa_flags & SA_RESETHAND) lf |= LINUX_SA_RESETHAND;
                lold->flags = lf;
                lold->mask = 0;
                for (int i = 1; i <= 31; i++) {
                    if (sigismember(&mac_old.sa_mask, i))
                        lold->mask |= (1ULL << (i - 1));
                }
            }
            return 0;
        }

        case LINUX_SYS_sigaltstack:
            return 0; // no-op for now

        case LINUX_SYS_write: {
            ssize_t ret = ::write((int)a0, (const void *)a1, (size_t)a2);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_read: {
            ssize_t ret = ::read((int)a0, (void *)a1, (size_t)a2);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_close: {
            int ret = ::close((int)a0);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_openat: {
            int dirfd = (int)a0;
            if (dirfd == LINUX_AT_FDCWD) dirfd = AT_FDCWD;
            const char *path = (const char *)a1;
            int flags = translateOpenFlags((int)a2);
            mode_t mode = (mode_t)a3;
            int ret = ::openat(dirfd, path, flags, mode);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_lseek: {
            off_t ret = ::lseek((int)a0, (off_t)a1, (int)a2);
            return ret >= 0 ? (long)ret : -errno;
        }

        case LINUX_SYS_fstat: {
            struct stat st;
            int ret = ::fstat((int)a0, &st);
            if (ret < 0) return -errno;
            // The game expects a Linux stat structure. The layout differs from macOS.
            // For basic use (size, mode, etc.) we copy key fields into the buffer.
            // Linux aarch64 struct stat layout:
            //   0x00: st_dev (8), 0x08: st_ino (8), 0x10: st_mode (4), 0x14: st_nlink (4)
            //   0x18: st_uid (4), 0x1c: st_gid (4), 0x20: st_rdev (8)
            //   0x28: padding (8), 0x30: st_size (8), 0x38: st_blksize (4), 0x3c: padding (4)
            //   0x40: st_blocks (8), 0x48: st_atime (8), 0x50: st_atime_nsec (8)
            //   0x58: st_mtime (8), 0x60: st_mtime_nsec (8)
            //   0x68: st_ctime (8), 0x70: st_ctime_nsec (8)
            struct linux_stat {
                uint64_t st_dev;
                uint64_t st_ino;
                uint32_t st_mode;
                uint32_t st_nlink;
                uint32_t st_uid;
                uint32_t st_gid;
                uint64_t st_rdev;
                uint64_t __pad1;
                int64_t  st_size;
                int32_t  st_blksize;
                int32_t  __pad2;
                int64_t  st_blocks;
                int64_t  st_atime_sec;
                int64_t  st_atime_nsec;
                int64_t  st_mtime_sec;
                int64_t  st_mtime_nsec;
                int64_t  st_ctime_sec;
                int64_t  st_ctime_nsec;
                uint32_t __unused4;
                uint32_t __unused5;
            };
            auto *ls = (struct linux_stat *)a1;
            memset(ls, 0, sizeof(*ls));
            ls->st_dev = st.st_dev;
            ls->st_ino = st.st_ino;
            ls->st_mode = st.st_mode;
            ls->st_nlink = st.st_nlink;
            ls->st_uid = st.st_uid;
            ls->st_gid = st.st_gid;
            ls->st_rdev = st.st_rdev;
            ls->st_size = st.st_size;
            ls->st_blksize = st.st_blksize;
            ls->st_blocks = st.st_blocks;
            ls->st_atime_sec = st.st_atimespec.tv_sec;
            ls->st_atime_nsec = st.st_atimespec.tv_nsec;
            ls->st_mtime_sec = st.st_mtimespec.tv_sec;
            ls->st_mtime_nsec = st.st_mtimespec.tv_nsec;
            ls->st_ctime_sec = st.st_ctimespec.tv_sec;
            ls->st_ctime_nsec = st.st_ctimespec.tv_nsec;
            return 0;
        }

        case LINUX_SYS_newfstatat: {
            // newfstatat(dirfd, pathname, statbuf, flags)
            int dirfd = (int)a0;
            if (dirfd == LINUX_AT_FDCWD) dirfd = AT_FDCWD;
            const char *path = (const char *)a1;
            struct stat st;
            int flags = 0;
            if (a3 & 0x100) flags |= AT_SYMLINK_NOFOLLOW; // AT_SYMLINK_NOFOLLOW
            if (a3 & 0x200) flags |= AT_EACCESS; // AT_EMPTY_PATH maps to fstatat with empty path
            int ret = ::fstatat(dirfd, path, &st, flags);
            if (ret < 0) return -errno;
            // Same linux_stat conversion as fstat
            struct linux_stat {
                uint64_t st_dev; uint64_t st_ino; uint32_t st_mode; uint32_t st_nlink;
                uint32_t st_uid; uint32_t st_gid; uint64_t st_rdev; uint64_t __pad1;
                int64_t st_size; int32_t st_blksize; int32_t __pad2; int64_t st_blocks;
                int64_t st_atime_sec; int64_t st_atime_nsec;
                int64_t st_mtime_sec; int64_t st_mtime_nsec;
                int64_t st_ctime_sec; int64_t st_ctime_nsec;
                uint32_t __unused4; uint32_t __unused5;
            };
            auto *ls = (struct linux_stat *)a2;
            memset(ls, 0, sizeof(*ls));
            ls->st_dev = st.st_dev; ls->st_ino = st.st_ino;
            ls->st_mode = st.st_mode; ls->st_nlink = st.st_nlink;
            ls->st_uid = st.st_uid; ls->st_gid = st.st_gid;
            ls->st_rdev = st.st_rdev; ls->st_size = st.st_size;
            ls->st_blksize = st.st_blksize; ls->st_blocks = st.st_blocks;
            ls->st_atime_sec = st.st_atimespec.tv_sec; ls->st_atime_nsec = st.st_atimespec.tv_nsec;
            ls->st_mtime_sec = st.st_mtimespec.tv_sec; ls->st_mtime_nsec = st.st_mtimespec.tv_nsec;
            ls->st_ctime_sec = st.st_ctimespec.tv_sec; ls->st_ctime_nsec = st.st_ctimespec.tv_nsec;
            return 0;
        }

        case LINUX_SYS_pipe2: {
            int *fds = (int *)a0;
            int ret = ::pipe(fds);
            if (ret < 0) return -errno;
            // Handle flags (O_CLOEXEC, O_NONBLOCK)
            if (a1 & LINUX_O_CLOEXEC) {
                fcntl(fds[0], F_SETFD, FD_CLOEXEC);
                fcntl(fds[1], F_SETFD, FD_CLOEXEC);
            }
            if (a1 & LINUX_O_NONBLOCK) {
                fcntl(fds[0], F_SETFL, O_NONBLOCK);
                fcntl(fds[1], F_SETFL, O_NONBLOCK);
            }
            return 0;
        }

        case LINUX_SYS_ppoll: {
            int ret = ::poll((struct pollfd *)a0, (nfds_t)a1,
                           a2 ? (int)(((struct timespec *)a2)->tv_sec * 1000 +
                                     ((struct timespec *)a2)->tv_nsec / 1000000) : -1);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_dup: {
            int ret = ::dup((int)a0);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_dup3: {
            int ret = ::dup2((int)a0, (int)a1);
            if (ret < 0) return -errno;
            if (a2 & LINUX_O_CLOEXEC)
                fcntl(ret, F_SETFD, FD_CLOEXEC);
            return ret;
        }

        case LINUX_SYS_fcntl: {
            int ret = ::fcntl((int)a0, (int)a1, a2);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_ioctl: {
            int ret = ::ioctl((int)a0, (unsigned long)a1, a2);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_mmap: {
            void *addr = (void *)a0;
            size_t length = (size_t)a1;
            int prot = translateMmapProt((int)a2);
            int flags = translateMmapFlags((int)a3);
            int fd = (int)a4;
            off_t offset = (off_t)a5;
            fprintf(stderr, "[mmap-shim] enter addr=%p len=0x%zx prot=0x%x(L=0x%x) flags=0x%x(L=0x%x) fd=%d off=0x%llx\n",
                    addr, length, prot, (int)a2, flags, (int)a3, fd, (long long)offset);
            void *ret = ::mmap(addr, length, prot, flags, fd, offset);
            int err = errno;
            fprintf(stderr, "[mmap-shim] exit  ret=%p errno=%d\n", ret, err);
            if (ret == MAP_FAILED) return -err;
            return (long)ret;
        }

        case LINUX_SYS_munmap: {
            int ret = ::munmap((void *)a0, (size_t)a1);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_mprotect: {
            int prot = translateMmapProt((int)a2);
            int ret = ::mprotect((void *)a0, (size_t)a1, prot);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_brk:
            // brk is not directly supported on macOS; return 0 (failure)
            // which causes the game's malloc to fall back to mmap
            return 0;

        case LINUX_SYS_tgkill: {
            // tgkill(tgid, tid, sig)
            // On macOS we just send the signal to the current process
            int sig = (int)a2;
            if (sig == 0) return 0; // signal 0 = check existence
            return ::kill(getpid(), sig) == 0 ? 0 : -errno;
        }

        case LINUX_SYS_pread64: {
            ssize_t ret = ::pread((int)a0, (void *)a1, (size_t)a2, (off_t)a3);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_pwrite64: {
            ssize_t ret = ::pwrite((int)a0, (const void *)a1, (size_t)a2, (off_t)a3);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_readv: {
            ssize_t ret = ::readv((int)a0, (const struct iovec *)a1, (int)a2);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_writev: {
            ssize_t ret = ::writev((int)a0, (const struct iovec *)a1, (int)a2);
            return ret >= 0 ? ret : -errno;
        }

        case LINUX_SYS_mkdirat: {
            int dirfd = (int)a0;
            if (dirfd == LINUX_AT_FDCWD) dirfd = AT_FDCWD;
            int ret = ::mkdirat(dirfd, (const char *)a1, (mode_t)a2);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_unlinkat: {
            int dirfd = (int)a0;
            if (dirfd == LINUX_AT_FDCWD) dirfd = AT_FDCWD;
            int flags = 0;
            if (a2 & 0x200) flags |= AT_REMOVEDIR; // Linux AT_REMOVEDIR
            int ret = ::unlinkat(dirfd, (const char *)a1, flags);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_renameat: {
            int olddirfd = (int)a0;
            int newdirfd = (int)a2;
            if (olddirfd == LINUX_AT_FDCWD) olddirfd = AT_FDCWD;
            if (newdirfd == LINUX_AT_FDCWD) newdirfd = AT_FDCWD;
            int ret = ::renameat(olddirfd, (const char *)a1, newdirfd, (const char *)a3);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_ftruncate: {
            int ret = ::ftruncate((int)a0, (off_t)a1);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_faccessat: {
            int dirfd = (int)a0;
            if (dirfd == LINUX_AT_FDCWD) dirfd = AT_FDCWD;
            int ret = ::faccessat(dirfd, (const char *)a1, (int)a2, 0);
            return ret == 0 ? 0 : -errno;
        }

        case LINUX_SYS_readlinkat: {
            int dirfd = (int)a0;
            if (dirfd == LINUX_AT_FDCWD) dirfd = AT_FDCWD;
            ssize_t ret = ::readlinkat(dirfd, (const char *)a1, (char *)a2, (size_t)a3);
            return ret >= 0 ? ret : -errno;
        }

        default: {
            static std::atomic<int> unknownCount{0};
            int n = unknownCount.fetch_add(1) + 1;
            if (n <= 20 || n % 10000 == 0) {
                Log::warn("SyscallPatch", "Unhandled Linux syscall %ld (count=%d)", sysno, n);
            }
            return -ENOSYS;
        }
    }
}

// ============================================================================
// ARM64 trampoline for patched SVC #0 instructions
// ============================================================================
//
// On Linux ARM64, SVC #0 preserves ALL registers except x0 (which gets the
// return value). Critically, x30 (LR) is preserved across SVC.
//
// We cannot use BL to call our trampoline because BL clobbers x30, losing the
// original value the game code had. Instead, we use a two-level scheme:
//
//   1. Each SVC #0 site is replaced with B (branch, not BL) to a per-site stub.
//   2. Each per-site stub:
//        a) Saves x30 on the stack (original LR is intact because B doesn't touch it)
//        b) Calls the shared trampoline via BL (which safely sets x30 = return addr in stub)
//        c) Restores x30 from the stack
//        d) Branches back to the instruction after the original SVC site
//
//   3. The shared trampoline:
//        - Saves all registers the C ABI might clobber
//        - Rearranges Linux syscall args (x8=sysno, x0-x5=args) to C convention
//        - Calls handleLinuxSyscall
//        - Restores registers (except x0 which has the return value)
//        - Returns via RET (to the per-site stub)

// --- ARM64 instruction encoding helpers ---
// These compute encodings programmatically to avoid hand-encoding errors.

// SUB Xd, Xn, #imm  (64-bit, no flags)
static inline uint32_t arm64_sub_imm(int Rd, int Rn, uint32_t imm12) {
    // sf=1, op=1, S=0, 10001, sh=00, imm12, Rn, Rd
    return 0xD1000000 | (imm12 << 10) | (Rn << 5) | Rd;
}
// ADD Xd, Xn, #imm  (64-bit, no flags)
static inline uint32_t arm64_add_imm(int Rd, int Rn, uint32_t imm12) {
    return 0x91000000 | (imm12 << 10) | (Rn << 5) | Rd;
}
// STP Xt1, Xt2, [Xn, #imm]  (signed offset, 64-bit)
static inline uint32_t arm64_stp(int Rt1, int Rt2, int Rn, int imm_bytes) {
    // imm7 = imm_bytes / 8 (signed, 7 bits)
    uint32_t imm7 = ((uint32_t)(imm_bytes / 8)) & 0x7F;
    return 0xA9000000 | (imm7 << 15) | (Rt2 << 10) | (Rn << 5) | Rt1;
}
// LDP Xt1, Xt2, [Xn, #imm]  (signed offset, 64-bit)
static inline uint32_t arm64_ldp(int Rt1, int Rt2, int Rn, int imm_bytes) {
    uint32_t imm7 = ((uint32_t)(imm_bytes / 8)) & 0x7F;
    return 0xA9400000 | (imm7 << 15) | (Rt2 << 10) | (Rn << 5) | Rt1;
}
// STP Xt1, Xt2, [Xn, #imm]!  (pre-indexed, 64-bit)
static inline uint32_t arm64_stp_pre(int Rt1, int Rt2, int Rn, int imm_bytes) {
    uint32_t imm7 = ((uint32_t)(imm_bytes / 8)) & 0x7F;
    return 0xA9800000 | (imm7 << 15) | (Rt2 << 10) | (Rn << 5) | Rt1;
}
// LDP Xt1, Xt2, [Xn], #imm  (post-indexed, 64-bit)
static inline uint32_t arm64_ldp_post(int Rt1, int Rt2, int Rn, int imm_bytes) {
    uint32_t imm7 = ((uint32_t)(imm_bytes / 8)) & 0x7F;
    return 0xA8C00000 | (imm7 << 15) | (Rt2 << 10) | (Rn << 5) | Rt1;
}
// STR Xt, [Xn, #imm]  (unsigned offset, 64-bit)
static inline uint32_t arm64_str(int Rt, int Rn, uint32_t imm_bytes) {
    uint32_t imm12 = imm_bytes / 8;
    return 0xF9000000 | (imm12 << 10) | (Rn << 5) | Rt;
}
// LDR Xt, [Xn, #imm]  (unsigned offset, 64-bit)
static inline uint32_t arm64_ldr(int Rt, int Rn, uint32_t imm_bytes) {
    uint32_t imm12 = imm_bytes / 8;
    return 0xF9400000 | (imm12 << 10) | (Rn << 5) | Rt;
}
// MOV Xd, Xm  (alias for ORR Xd, XZR, Xm)
static inline uint32_t arm64_mov(int Rd, int Rm) {
    return 0xAA0003E0 | (Rm << 16) | Rd;
}
// RET (to x30)
static inline uint32_t arm64_ret() { return 0xD65F03C0; }
// NOP
static inline uint32_t arm64_nop() { return 0xD503201F; }
// BLR Xn
static inline uint32_t arm64_blr(int Rn) { return 0xD63F0000 | (Rn << 5); }

// Register constants
static constexpr int SP = 31;
static constexpr int XZR = 31;
static constexpr int LR = 30;

// Build the shared trampoline at the given address. Called via BL from per-site stubs.
// On entry: x30 = return address in per-site stub. All other regs = game state.
// On exit: x0 = syscall result, x1-x18 restored, returns to per-site stub via RET.
static int buildSharedTrampoline(uint32_t *code) {
    int i = 0;

    // Allocate 176 bytes on stack (10 pairs + 1 single = 168, rounded to 16)
    code[i++] = arm64_sub_imm(SP, SP, 176);

    // Save registers
    code[i++] = arm64_stp(0, 1, SP, 0);       // x0, x1 at [sp, #0]
    code[i++] = arm64_stp(2, 3, SP, 16);      // x2, x3 at [sp, #16]
    code[i++] = arm64_stp(4, 5, SP, 32);      // x4, x5 at [sp, #32]
    code[i++] = arm64_stp(6, 7, SP, 48);      // x6, x7 at [sp, #48]
    code[i++] = arm64_stp(8, 9, SP, 64);      // x8, x9 at [sp, #64]
    code[i++] = arm64_stp(10, 11, SP, 80);    // x10, x11 at [sp, #80]
    code[i++] = arm64_stp(12, 13, SP, 96);    // x12, x13 at [sp, #96]
    code[i++] = arm64_stp(14, 15, SP, 112);   // x14, x15 at [sp, #112]
    code[i++] = arm64_stp(16, 17, SP, 128);   // x16, x17 at [sp, #128]
    code[i++] = arm64_stp(18, 29, SP, 144);   // x18, x29 at [sp, #144]
    code[i++] = arm64_str(LR, SP, 160);       // x30 at [sp, #160]

    // Rearrange arguments for C call:
    // handleLinuxSyscall(sysno, a0, a1, a2, a3, a4, a5)
    //                    x0     x1  x2  x3  x4  x5  x6
    // From: x8=sysno, x0=a0, x1=a1, x2=a2, x3=a3, x4=a4, x5=a5
    // Shift in reverse order to avoid clobbering:
    code[i++] = arm64_mov(6, 5);   // x6 = x5 (a5)
    code[i++] = arm64_mov(5, 4);   // x5 = x4 (a4)
    code[i++] = arm64_mov(4, 3);   // x4 = x3 (a3)
    code[i++] = arm64_mov(3, 2);   // x3 = x2 (a2)
    code[i++] = arm64_mov(2, 1);   // x2 = x1 (a1)
    code[i++] = arm64_mov(1, 0);   // x1 = x0 (a0)
    code[i++] = arm64_mov(0, 8);   // x0 = x8 (sysno)

    // Load address of handleLinuxSyscall from literal pool
    // LDR x16, <literal> — placeholder, will fix offset after
    int ldrIdx = i;
    code[i++] = 0x58000010; // ldr x16, <literal>

    // blr x16 — call handleLinuxSyscall
    code[i++] = arm64_blr(16);

    // x0 now has the syscall return value.
    // Restore all registers except x0.
    code[i++] = arm64_ldr(LR, SP, 160);       // x30 from [sp, #160]
    code[i++] = arm64_ldp(18, 29, SP, 144);   // x18, x29 from [sp, #144]
    code[i++] = arm64_ldp(16, 17, SP, 128);   // x16, x17 from [sp, #128]
    code[i++] = arm64_ldp(14, 15, SP, 112);   // x14, x15 from [sp, #112]
    code[i++] = arm64_ldp(12, 13, SP, 96);    // x12, x13 from [sp, #96]
    code[i++] = arm64_ldp(10, 11, SP, 80);    // x10, x11 from [sp, #80]
    code[i++] = arm64_ldp(8, 9, SP, 64);      // x8, x9 from [sp, #64]
    code[i++] = arm64_ldp(6, 7, SP, 48);      // x6, x7 from [sp, #48]
    code[i++] = arm64_ldp(4, 5, SP, 32);      // x4, x5 from [sp, #32]
    code[i++] = arm64_ldp(2, 3, SP, 16);      // x2, x3 from [sp, #16]
    code[i++] = arm64_ldr(1, SP, 8);          // x1 from [sp, #8] (x0 has return value)

    code[i++] = arm64_add_imm(SP, SP, 176);   // deallocate stack frame
    code[i++] = arm64_ret();                   // return to per-site stub

    // Align to 8 bytes for the literal pool
    if (i & 1) {
        code[i++] = arm64_nop();
    }

    // Literal pool: 64-bit address of handleLinuxSyscall
    int literalIdx = i;
    uint64_t addr = (uint64_t)(void *)handleLinuxSyscall;
    code[i++] = (uint32_t)(addr & 0xFFFFFFFF);
    code[i++] = (uint32_t)(addr >> 32);

    // Fix up the LDR literal instruction
    // LDR Xt, <label> encoding: 0x58000000 | (imm19 << 5) | Rt
    // imm19 = offset in 4-byte units from the LDR instruction to the literal
    int32_t offset = literalIdx - ldrIdx;
    code[ldrIdx] = 0x58000000 | ((offset & 0x7FFFF) << 5) | 16; // Rt = x16

    return i; // return number of 32-bit words used
}

// Build a per-site stub for one SVC #0 site.
// The stub:
//   stp x30, xzr, [sp, #-16]!    ; save original x30 (B preserved it)
//   bl  shared_trampoline          ; call shared handler
//   ldp x30, xzr, [sp], #16      ; restore original x30
//   b   (svc_addr + 4)            ; return to instruction after SVC
//
// Returns the number of 32-bit words used, or 0 if out of B range.
static int buildPerSiteStub(uint32_t *stubCode, uintptr_t svcAddr,
                             uintptr_t sharedTrampolineAddr) {
    int i = 0;

    // stp x30, xzr, [sp, #-16]!  (pre-indexed)
    stubCode[i++] = arm64_stp_pre(LR, XZR, SP, -16);

    // bl shared_trampoline
    {
        int64_t off = (int64_t)sharedTrampolineAddr - (int64_t)&stubCode[i];
        int64_t imm26 = off / 4;
        if (imm26 < -(1 << 25) || imm26 >= (1 << 25)) return 0;
        stubCode[i++] = 0x94000000 | ((uint32_t)imm26 & 0x03FFFFFF);
    }

    // ldp x30, xzr, [sp], #16  (post-indexed)
    stubCode[i++] = arm64_ldp_post(LR, XZR, SP, 16);

    // b (svc_addr + 4)
    {
        uintptr_t returnAddr = svcAddr + 4;
        int64_t off = (int64_t)returnAddr - (int64_t)&stubCode[i];
        int64_t imm26 = off / 4;
        if (imm26 < -(1 << 25) || imm26 >= (1 << 25)) return 0;
        stubCode[i++] = 0x14000000 | ((uint32_t)imm26 & 0x03FFFFFF);
    }

    return i;
}

// Patch SVC #0 instructions in a region, creating per-site stubs that call
// the shared trampoline. Uses B (not BL) to preserve x30.
static int patchRegion(uintptr_t regionBase, size_t regionSize,
                       uint32_t *stubArea, int *stubOffset, int stubCapacity,
                       uintptr_t sharedTrampolineAddr, size_t pageSize) {
    const uint32_t SVC_0 = 0xd4000001;
    int patchCount = 0;
    int outOfRange = 0;

    // Make the region writable
    uintptr_t alignedBase = regionBase & ~(pageSize - 1);
    uintptr_t alignedEnd = (regionBase + regionSize + pageSize - 1) & ~(pageSize - 1);
    size_t alignedSize = alignedEnd - alignedBase;

    kern_return_t kr = vm_protect(mach_task_self(),
                                   (vm_address_t)alignedBase, alignedSize,
                                   FALSE,
                                   VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (kr != KERN_SUCCESS) {
        Log::error("SyscallPatch", "vm_protect(RW|COPY) failed for 0x%lx+0x%zx: %d",
                   (unsigned long)alignedBase, alignedSize, kr);
        return -1;
    }

    uint32_t *codeStart = (uint32_t *)regionBase;
    uint32_t *codeEnd = (uint32_t *)(regionBase + regionSize);

    for (uint32_t *pc = codeStart; pc < codeEnd; pc++) {
        if (*pc != SVC_0) continue;

        // Check if we have room for a 4-instruction stub
        if (*stubOffset + 4 > stubCapacity) {
            Log::error("SyscallPatch", "Stub area full at %d/%d words", *stubOffset, stubCapacity);
            break;
        }

        // Build the per-site stub
        uint32_t *stubStart = &stubArea[*stubOffset];
        int stubSize = buildPerSiteStub(stubStart, (uintptr_t)pc, sharedTrampolineAddr);
        if (stubSize == 0) {
            outOfRange++;
            continue;
        }

        // Patch SVC #0 → B stub
        int64_t offset = (int64_t)stubStart - (int64_t)pc;
        int64_t imm26 = offset / 4;

        if (imm26 < -(1 << 25) || imm26 >= (1 << 25)) {
            outOfRange++;
            continue;
        }

        uint32_t b = 0x14000000 | ((uint32_t)imm26 & 0x03FFFFFF);
        *pc = b;
        *stubOffset += stubSize;
        patchCount++;
    }

    // Flush instruction cache
    sys_icache_invalidate((void *)regionBase, regionSize);

    // Restore to RX
    vm_protect(mach_task_self(),
               (vm_address_t)alignedBase, alignedSize,
               FALSE,
               VM_PROT_READ | VM_PROT_EXECUTE);

    if (outOfRange > 0) {
        Log::warn("SyscallPatch", "  %d SVC #0 out of range in region 0x%lx",
                  outOfRange, (unsigned long)regionBase);
    }

    return patchCount;
}

// Allocate executable memory reachable by ARM64 B/BL from every address in
// [reachStart, reachEnd]. BL has ±128MB range, so the trampoline must satisfy
// (trampoline - reachStart) ≤ +128MB AND (reachEnd - trampoline) ≤ +128MB,
// i.e. trampoline ∈ [reachEnd - 128MB, reachStart + 128MB]. Uses mach_vm_region
// to walk gaps in that window.
static void *allocTrampolineNear(uintptr_t reachStart, uintptr_t reachEnd,
                                 size_t allocSize, size_t pageSize,
                                 uintptr_t /*codeRangeStart*/, uintptr_t /*codeRangeEnd*/) {
    allocSize = (allocSize + pageSize - 1) & ~(pageSize - 1);
    const int64_t BL_RANGE = 128LL * 1024 * 1024;
    // Leave a small margin so the per-site stub at end-of-area is still
    // in range (allocSize fits within BL_RANGE comfortably).
    const int64_t MARGIN = (int64_t)allocSize + 4096;

    int64_t winLow  = (int64_t)reachEnd - BL_RANGE + MARGIN;
    int64_t winHigh = (int64_t)reachStart + BL_RANGE - MARGIN;
    if (winHigh <= winLow + (int64_t)allocSize) {
        fprintf(stderr, "[trampoline] window collapsed: reach=[0x%lx,0x%lx] win=[0x%llx,0x%llx]\n",
                (unsigned long)reachStart, (unsigned long)reachEnd,
                (long long)winLow, (long long)winHigh);
        return MAP_FAILED;
    }
    uintptr_t windowStart = winLow  < 0 ? 0 : (uintptr_t)winLow;
    uintptr_t windowEnd   = (uintptr_t)winHigh;
    windowStart &= ~(pageSize - 1);
    windowEnd   = (windowEnd + pageSize - 1) & ~(pageSize - 1);
    uintptr_t targetAddr = (reachStart + reachEnd) / 2; // for logging only

    // First pass: walk mach_vm_region from windowStart; each gap between
    // mapped regions is a free range. Try MAP_FIXED at the gap.
    fprintf(stderr, "[trampoline] target=0x%lx window=[0x%lx,0x%lx]\n",
            (unsigned long)targetAddr, (unsigned long)windowStart, (unsigned long)windowEnd);
    mach_vm_address_t cursor = windowStart;
    int gapTries = 0;
    while (cursor < windowEnd && gapTries < 256) {
        mach_vm_address_t addr = cursor;
        mach_vm_size_t size = 0;
        vm_region_basic_info_data_64_t info;
        mach_msg_type_number_t infoCnt = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t objName = MACH_PORT_NULL;
        kern_return_t kr = mach_vm_region(mach_task_self(), &addr, &size,
                                          VM_REGION_BASIC_INFO_64,
                                          (vm_region_info_t)&info, &infoCnt,
                                          &objName);
        if (kr != KERN_SUCCESS) {
            // No more regions above cursor → everything beyond is free.
            fprintf(stderr, "[trampoline] vm_region from 0x%lx → kr=%d (no more regions)\n",
                    (unsigned long)cursor, kr);
            addr = windowEnd;
            size = 0;
        } else {
            fprintf(stderr, "[trampoline] vm_region from 0x%lx → mapped [0x%lx, 0x%lx]\n",
                    (unsigned long)cursor, (unsigned long)addr, (unsigned long)(addr + size));
        }
        if (addr > cursor) {
            uintptr_t gapEnd = std::min((uintptr_t)addr, windowEnd);
            if (gapEnd > cursor && (gapEnd - cursor) >= allocSize) {
                // First try with MAP_JIT (W^X required on Apple Silicon).
                void *p = mmap((void *)cursor, allocSize,
                               PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT | MAP_FIXED,
                               -1, 0);
                if (p == MAP_FAILED) {
                    int e = errno;
                    fprintf(stderr, "[trampoline] mmap FIXED+JIT @0x%lx failed errno=%d, trying RW-then-RX\n",
                            (unsigned long)cursor, e);
                    // Fallback: alloc RW (no JIT, no EXEC), caller writes,
                    // then we mprotect to RX before patching.
                    p = mmap((void *)cursor, allocSize,
                             PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                             -1, 0);
                }
                if (p != MAP_FAILED) {
                    int64_t toStart = (int64_t)p - (int64_t)reachStart;
                    int64_t toEnd   = (int64_t)reachEnd   - (int64_t)p;
                    if (toStart >= -BL_RANGE && toStart <= BL_RANGE &&
                        toEnd   >= -BL_RANGE && toEnd   <= BL_RANGE) {
                        Log::info("SyscallPatch", "  Trampoline alloc (gap): got=%p toStart=%lldMB toEnd=%lldMB",
                                  p, (long long)(toStart/(1024*1024)), (long long)(toEnd/(1024*1024)));
                        return p;
                    }
                    fprintf(stderr, "[trampoline] got %p but toStart=%lldMB toEnd=%lldMB out of BL range\n",
                            p, (long long)(toStart/(1024*1024)), (long long)(toEnd/(1024*1024)));
                    munmap(p, allocSize);
                }
                gapTries++;
            }
        }
        if (kr != KERN_SUCCESS) break;
        cursor = addr + size;
        if (cursor <= addr) break;  // overflow guard
    }
    fprintf(stderr, "[trampoline] gap scan exhausted for target=0x%lx\n",
            (unsigned long)targetAddr);

    (void)targetAddr;
    return MAP_FAILED;
}

// Data structure to collect segment info for the two-pass approach
struct CodeSegment {
    size_t base;
    size_t size;
};

struct SegmentCollector {
    std::vector<CodeSegment> segments;
    int svcCount;
    size_t minAddr;
    size_t maxAddr;
};

static void collectSegmentCallback(size_t base, size_t size, void *ctx) {
    auto *sc = (SegmentCollector *)ctx;
    sc->segments.push_back({base, size});
    if (base < sc->minAddr) sc->minAddr = base;
    if (base + size > sc->maxAddr) sc->maxAddr = base + size;

    // Count SVC #0 instructions in this segment
    const uint32_t SVC_0 = 0xd4000001;
    for (uint32_t *pc = (uint32_t *)base;
         pc < (uint32_t *)(base + size); pc++) {
        if (*pc == SVC_0) sc->svcCount++;
    }
}

void patchSVCInstructions(void *handle) {
    // Enumerate actual executable segments (avoids reading unmapped gaps)
    SegmentCollector collector;
    collector.svcCount = 0;
    collector.minAddr = SIZE_MAX;
    collector.maxAddr = 0;
    linker::enumerate_code_segments(handle, collectSegmentCallback, &collector);

    if (collector.segments.empty()) {
        Log::error("SyscallPatch", "No executable segments found");
        return;
    }

    Log::info("SyscallPatch", "Found %zu executable segments, range 0x%zx-0x%zx (%zu MB)",
              collector.segments.size(), collector.minAddr, collector.maxAddr,
              (collector.maxAddr - collector.minAddr) / (1024*1024));
    for (size_t i = 0; i < collector.segments.size(); i++) {
        Log::info("SyscallPatch", "  Segment %zu: 0x%zx + 0x%zx (%zu KB)",
                  i, collector.segments[i].base, collector.segments[i].size,
                  collector.segments[i].size / 1024);
    }

    // Stash the load base so the EXC_BAD_ACCESS handler can compute PC/LR
    // offsets within libminecraftpe for symbolic lookup against the .so file.
    g_libminecraftpe_load_base.store(collector.minAddr, std::memory_order_relaxed);

    Log::info("SyscallPatch", "Found %d SVC #0 instructions to patch", collector.svcCount);
    if (collector.svcCount == 0) return;

    size_t pageSize = getpagesize();

    // Process in ~50 MB chunks. Each chunk gets its own trampoline allocation
    // (shared trampoline + per-site stubs) placed nearby. Using 50MB ensures
    // that a trampoline placed at most 128MB from the chunk center can also
    // reach 25MB back to the furthest SVC in the chunk.
    const size_t CHUNK_SIZE = 50 * 1024 * 1024;
    int totalPatched = 0;

    // Flatten all segment data into chunk ranges
    size_t rangeStart = collector.minAddr;
    size_t rangeEnd = collector.maxAddr;

    for (size_t chunkStart = rangeStart; chunkStart < rangeEnd; chunkStart += CHUNK_SIZE) {
        size_t chunkEnd = std::min(chunkStart + CHUNK_SIZE, rangeEnd);

        // Count SVCs in this chunk (across all segments overlapping this chunk)
        int chunkSvcCount = 0;
        for (auto &seg : collector.segments) {
            size_t segEnd = seg.base + seg.size;
            if (seg.base >= chunkEnd || segEnd <= chunkStart) continue;
            // Overlap region
            size_t overlapStart = std::max(seg.base, chunkStart);
            size_t overlapEnd = std::min(segEnd, chunkEnd);
            const uint32_t SVC_0 = 0xd4000001;
            for (uint32_t *pc = (uint32_t *)overlapStart;
                 pc < (uint32_t *)overlapEnd; pc++) {
                if (*pc == SVC_0) chunkSvcCount++;
            }
        }

        if (chunkSvcCount == 0) continue;

        // Allocate trampoline for this chunk
        size_t sharedBytes = 256;
        size_t stubsBytes = (size_t)chunkSvcCount * 16;
        size_t allocSize = sharedBytes + stubsBytes;
        allocSize = (allocSize + pageSize - 1) & ~(pageSize - 1);

        void *trampolineMem = allocTrampolineNear(chunkStart, chunkEnd, allocSize, pageSize,
                                                   rangeStart, rangeEnd);
        if (trampolineMem == MAP_FAILED) {
            // No nearby gap — replace SVCs in this chunk with BRK #0xCAFE so
            // the Mach handler picks them up via EXC_BREAKPOINT. Slower than
            // the trampoline path but reliable regardless of signal context.
            Log::warn("SyscallPatch", "No trampoline gap for chunk 0x%zx (%d SVCs); using BRK fallback",
                       chunkStart, chunkSvcCount);
            const uint32_t SVC_0 = 0xd4000001;
            const uint32_t BRK_CAFE = 0xd4395fc0; // brk #0xCAFE
            for (auto &seg : collector.segments) {
                size_t segEnd = seg.base + seg.size;
                if (seg.base >= chunkEnd || segEnd <= chunkStart) continue;
                size_t overlapStart = std::max(seg.base, chunkStart);
                size_t overlapEnd = std::min(segEnd, chunkEnd);
                uintptr_t alignedBase = overlapStart & ~(pageSize - 1);
                uintptr_t alignedEnd = (overlapEnd + pageSize - 1) & ~(pageSize - 1);
                vm_protect(mach_task_self(), (vm_address_t)alignedBase,
                           alignedEnd - alignedBase, FALSE,
                           VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
                int brkCount = 0;
                for (uint32_t *pc = (uint32_t *)overlapStart;
                     pc < (uint32_t *)overlapEnd; pc++) {
                    if (*pc == SVC_0) { *pc = BRK_CAFE; brkCount++; }
                }
                sys_icache_invalidate((void *)overlapStart, overlapEnd - overlapStart);
                vm_protect(mach_task_self(), (vm_address_t)alignedBase,
                           alignedEnd - alignedBase, FALSE,
                           VM_PROT_READ | VM_PROT_EXECUTE);
                totalPatched += brkCount;
            }
            continue;
        }

        Log::info("SyscallPatch", "Chunk 0x%zx-0x%zx: %d SVCs, trampoline at %p",
                  chunkStart, chunkEnd, chunkSvcCount, trampolineMem);

        pthread_jit_write_protect_np(false);

        uint32_t *codeArea = (uint32_t *)trampolineMem;
        int sharedSize32 = buildSharedTrampoline(codeArea);
        uintptr_t sharedAddr = (uintptr_t)trampolineMem;

        int stubStartOffset = (sharedSize32 + 3) & ~3;
        int stubCapacity = (int)(allocSize / 4) - stubStartOffset;
        int stubOffset = stubStartOffset;

        // Patch segments that overlap this chunk
        for (auto &seg : collector.segments) {
            size_t segEnd = seg.base + seg.size;
            if (seg.base >= chunkEnd || segEnd <= chunkStart) continue;
            size_t overlapStart = std::max(seg.base, chunkStart);
            size_t overlapEnd = std::min(segEnd, chunkEnd);
            size_t overlapSize = overlapEnd - overlapStart;

            int n = patchRegion(overlapStart, overlapSize, codeArea, &stubOffset,
                               stubCapacity, sharedAddr, pageSize);
            if (n >= 0) totalPatched += n;
        }

        pthread_jit_write_protect_np(true);
        // Allocator's RW-fallback path returns memory without PROT_EXEC. Promote
        // to RX now that the trampoline + per-site stubs are written. For real
        // MAP_JIT pages this is a no-op (pthread_jit_write_protect_np already
        // handled the W→X flip), so calling it unconditionally is safe.
        if (mprotect(trampolineMem, allocSize, PROT_READ | PROT_EXEC) != 0) {
            Log::warn("SyscallPatch", "mprotect(RX) for trampoline %p failed: %s",
                      trampolineMem, strerror(errno));
        }
        sys_icache_invalidate(trampolineMem, allocSize);
    }

    Log::info("SyscallPatch", "Total: patched %d SVC #0 instructions", totalPatched);
}

// ============================================================================
// Mach exception handler (fallback for any SVC #0 we missed)
// ============================================================================

#pragma pack(push, 4)
typedef struct {
    mach_msg_header_t Head;
    mach_msg_body_t msgh_body;
    mach_msg_port_descriptor_t thread;
    mach_msg_port_descriptor_t task;
    NDR_record_t NDR;
    exception_type_t exception;
    mach_msg_type_number_t codeCnt;
    int64_t code[2];
} ExceptionMessage;

typedef struct {
    mach_msg_header_t Head;
    NDR_record_t NDR;
    kern_return_t RetCode;
} ExceptionReply;
#pragma pack(pop)

static void *exceptionHandlerThread(void *) {
    pthread_setname_np("Linux Syscall Handler");

    // Mach exception messages can include trailers and extra descriptors.
    // Use a generous buffer plus MACH_RCV_LARGE so the kernel tells us the
    // real size when our buffer is too small.
    constexpr size_t kRecvBufSize = 4096;
    alignas(ExceptionMessage) uint8_t buf[kRecvBufSize];

    while (true) {
        ExceptionMessage &msg = *reinterpret_cast<ExceptionMessage *>(buf);
        mach_msg_return_t mr = mach_msg(&msg.Head,
                                        MACH_RCV_MSG | MACH_RCV_LARGE,
                                        0, sizeof(buf), exceptionPort,
                                        MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
        if (mr != MACH_MSG_SUCCESS) {
            // Log once per second at most to avoid flooding logs/io
            static int logged = 0;
            if ((logged++ & 0xff) == 0) {
                Log::error("SyscallHandler", "mach_msg receive failed: 0x%x", mr);
            }
            continue;
        }

        arm_thread_state64_t state;
        mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
        kern_return_t kr = thread_get_state(msg.thread.name,
                                           ARM_THREAD_STATE64,
                                           (thread_state_t)&state,
                                           &count);
        if (kr != KERN_SUCCESS) {
            Log::error("SyscallHandler", "thread_get_state failed: %d", kr);
            ExceptionReply reply;
            reply.Head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(msg.Head.msgh_bits), 0);
            reply.Head.msgh_size = sizeof(reply);
            reply.Head.msgh_remote_port = msg.Head.msgh_remote_port;
            reply.Head.msgh_local_port = MACH_PORT_NULL;
            reply.Head.msgh_id = msg.Head.msgh_id + 100;
            reply.NDR = NDR_record;
            reply.RetCode = KERN_FAILURE;
            mach_msg(&reply.Head, MACH_SEND_MSG, sizeof(reply), 0,
                    MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
            continue;
        }

        // Verify this is an SVC #0 (0xd4000001).
        //
        // On macOS arm64 the kernel auto-advances PC past the SVC instruction
        // before delivering EXC_SYSCALL / EXC_BAD_INSTRUCTION, so the actual
        // SVC sits at PC-4. For other exception classes (EXC_BAD_ACCESS in
        // patched/trampolined code) PC may still point at the offending insn.
        // Probe both PC and PC-4 and dispatch from whichever matches.
        uint32_t insn_at_pc = 0;
        uint32_t insn_at_prev = 0;
        if (state.__pc >= 0x100008) {
            vm_size_t outSize = 0;
            vm_read_overwrite(mach_task_self(), (vm_address_t)state.__pc,
                              sizeof(uint32_t), (vm_address_t)&insn_at_pc, &outSize);
            vm_read_overwrite(mach_task_self(), (vm_address_t)(state.__pc - 4),
                              sizeof(uint32_t), (vm_address_t)&insn_at_prev, &outSize);
        }
        const uint32_t SVC_0    = 0xd4000001;
        const uint32_t BRK_CAFE = 0xd4395fc0; // brk #0xCAFE used by trampoline fallback
        bool svc_already_advanced = (insn_at_prev == SVC_0 || insn_at_prev == BRK_CAFE);
        bool svc_at_pc            = (insn_at_pc   == SVC_0 || insn_at_pc   == BRK_CAFE);
        bool is_svc               = svc_already_advanced || svc_at_pc;

        // BRK skip (disabled — global cxa_throw patch reverted; BRK now legit).
        if (false && !is_svc && msg.exception == 6 /* EXC_BREAKPOINT */) {
            uint32_t brk_mask = 0xffe0001f;
            uint32_t brk_match = 0xd4200000;
            if ((insn_at_pc & brk_mask) == brk_match) {
                static std::atomic<long long> brk_skip{0};
                long long n = brk_skip.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 5 || (n & (n - 1)) == 0) {
                    Log::info("SyscallHandler",
                              "BRK skip #%lld at PC=0x%llx (insn=0x%08x) — assuming post-throw trap",
                              n, (unsigned long long)state.__pc, insn_at_pc);
                }
                state.__pc += 4;
                thread_set_state(msg.thread.name, ARM_THREAD_STATE64,
                                 (thread_state_t)&state, ARM_THREAD_STATE64_COUNT);
                ExceptionReply reply;
                reply.Head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(msg.Head.msgh_bits), 0);
                reply.Head.msgh_size = sizeof(reply);
                reply.Head.msgh_remote_port = msg.Head.msgh_remote_port;
                reply.Head.msgh_local_port = MACH_PORT_NULL;
                reply.Head.msgh_id = msg.Head.msgh_id + 100;
                reply.NDR = NDR_record;
                reply.RetCode = KERN_SUCCESS;
                mach_msg(&reply.Head, MACH_SEND_MSG, sizeof(reply), 0,
                         MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
                mach_port_deallocate(mach_task_self(), msg.thread.name);
                mach_port_deallocate(mach_task_self(), msg.task.name);
                continue;
            }
        }

        // macOS arm64 traps certain MRS reads (CTR_EL0, DCZID_EL0, CNTFRQ_EL0)
        // that are "unprivileged" in ARM ARM terms but blocked in user JIT
        // pages. The TPIDR patcher only rewrites TPIDR_EL0; emulate the rest
        // here so libminecraftpe's cache/timer probes succeed.
        if (!is_svc && msg.exception == 2 /* EXC_BAD_INSTRUCTION */) {
            const uint32_t MRS_CTR_EL0    = 0xd53b0020; // mrs Xt, CTR_EL0    +Rt
            const uint32_t MRS_DCZID_EL0  = 0xd53b00e0; // mrs Xt, DCZID_EL0  +Rt
            const uint32_t MRS_CNTFRQ_EL0 = 0xd53be000; // mrs Xt, CNTFRQ_EL0 +Rt
            const uint32_t MRS_CNTVCT_EL0 = 0xd53be040; // mrs Xt, CNTVCT_EL0 +Rt
            uint32_t opcode = insn_at_pc & 0xffffffe0;
            uint8_t  rt     = insn_at_pc & 0x1f;
            uint64_t value  = 0;
            bool emulated   = false;
            if (opcode == MRS_CTR_EL0)    { value = 0x8444c004ULL; emulated = true; }
            else if (opcode == MRS_DCZID_EL0)  { value = 0x4ULL;        emulated = true; }
            else if (opcode == MRS_CNTFRQ_EL0) { value = 24000000ULL;   emulated = true; }
            else if (opcode == MRS_CNTVCT_EL0) {
                struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
                value = (uint64_t)ts.tv_sec * 24000000ULL + (uint64_t)ts.tv_nsec * 24ULL / 1000ULL;
                emulated = true;
            }
            if (emulated) {
                static std::atomic<long long> emu_count{0};
                long long n = emu_count.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 5 || (n & (n-1)) == 0) {
                    Log::info("SyscallHandler",
                              "Emulated MRS opcode=0x%08x rt=x%u value=0x%llx PC=0x%llx (n=%lld)",
                              insn_at_pc, (unsigned)rt, (unsigned long long)value,
                              (unsigned long long)state.__pc, n);
                }
                if (rt < 31) state.__x[rt] = value;
                state.__pc += 4;
                kern_return_t skr = thread_set_state(msg.thread.name,
                                                    ARM_THREAD_STATE64,
                                                    (thread_state_t)&state,
                                                    ARM_THREAD_STATE64_COUNT);
                if (skr != KERN_SUCCESS) {
                    Log::error("SyscallHandler", "thread_set_state (MRS emu) failed: %d", skr);
                }
                ExceptionReply reply;
                reply.Head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(msg.Head.msgh_bits), 0);
                reply.Head.msgh_size = sizeof(reply);
                reply.Head.msgh_remote_port = msg.Head.msgh_remote_port;
                reply.Head.msgh_local_port = MACH_PORT_NULL;
                reply.Head.msgh_id = msg.Head.msgh_id + 100;
                reply.NDR = NDR_record;
                reply.RetCode = KERN_SUCCESS;
                mach_msg(&reply.Head, MACH_SEND_MSG, sizeof(reply), 0,
                         MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
                mach_port_deallocate(mach_task_self(), msg.thread.name);
                mach_port_deallocate(mach_task_self(), msg.task.name);
                continue;
            }
        }

        // EXC_BAD_ACCESS bypass: if a libsystem function (e.g. SIMD strlen)
        // is being called by libminecraftpe / libcurl / libc++ with a tiny
        // bogus pointer (< 0x10000 — the zero-page), this is almost certainly
        // a NULL-base struct-field deref upstream that we don't control. Bail
        // out of the libsystem call by setting x0=0 (return value) and
        // jumping to LR. The caller proceeds as if the function returned 0 /
        // empty string. Limited to PC inside dyld_shared_cache (≥ 0x180000000)
        // to avoid hiding our own bugs.
        if (!is_svc && msg.exception == 1 /* EXC_BAD_ACCESS */) {
            uint64_t fault_addr = (uint64_t)msg.code[1];
            bool in_dyld_cache = state.__pc >= 0x180000000ULL &&
                                 state.__pc <  0x250000000ULL;
            if (in_dyld_cache && fault_addr < 0x100000000ULL && state.__lr != 0) {
                static std::atomic<long long> bypass_count{0};
                long long n = bypass_count.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 5 || (n & (n - 1)) == 0) {
                    Log::info("SyscallHandler",
                              "libsystem null-deref bypass #%lld: PC=0x%llx LR=0x%llx fault=0x%llx -> x0=0, pc=lr",
                              n,
                              (unsigned long long)state.__pc,
                              (unsigned long long)state.__lr,
                              (unsigned long long)fault_addr);
                }
                state.__x[0] = 0;
                state.__pc   = state.__lr;
                kern_return_t skr = thread_set_state(msg.thread.name,
                                                    ARM_THREAD_STATE64,
                                                    (thread_state_t)&state,
                                                    ARM_THREAD_STATE64_COUNT);
                if (skr != KERN_SUCCESS) {
                    Log::error("SyscallHandler", "thread_set_state (bypass) failed: %d", skr);
                }
                ExceptionReply reply;
                reply.Head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(msg.Head.msgh_bits), 0);
                reply.Head.msgh_size = sizeof(reply);
                reply.Head.msgh_remote_port = msg.Head.msgh_remote_port;
                reply.Head.msgh_local_port = MACH_PORT_NULL;
                reply.Head.msgh_id = msg.Head.msgh_id + 100;
                reply.NDR = NDR_record;
                reply.RetCode = KERN_SUCCESS;
                mach_msg(&reply.Head, MACH_SEND_MSG, sizeof(reply), 0,
                         MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
                mach_port_deallocate(mach_task_self(), msg.thread.name);
                mach_port_deallocate(mach_task_self(), msg.task.name);
                continue;
            }
        }

        if (!is_svc) {
            // EXC_BAD_ACCESS=1, EXC_BAD_INSTRUCTION=2, EXC_BREAKPOINT=7
            Log::error("SyscallHandler", "FATAL exception: type=%d code=0x%llx,0x%llx",
                       msg.exception,
                       (unsigned long long)msg.code[0],
                       (unsigned long long)msg.code[1]);
            Log::error("SyscallHandler", "  fault_addr=0x%llx PC=0x%llx LR=0x%llx SP=0x%llx",
                       (unsigned long long)msg.code[1],
                       (unsigned long long)state.__pc,
                       (unsigned long long)state.__lr,
                       (unsigned long long)state.__sp);
            Log::error("SyscallHandler", "  x0=0x%llx x1=0x%llx x2=0x%llx x3=0x%llx",
                       (unsigned long long)state.__x[0], (unsigned long long)state.__x[1],
                       (unsigned long long)state.__x[2], (unsigned long long)state.__x[3]);
            Log::error("SyscallHandler", "  x4=0x%llx x5=0x%llx x6=0x%llx x7=0x%llx",
                       (unsigned long long)state.__x[4], (unsigned long long)state.__x[5],
                       (unsigned long long)state.__x[6], (unsigned long long)state.__x[7]);
            Log::error("SyscallHandler", "  x8=0x%llx x9=0x%llx x10=0x%llx x16=0x%llx",
                       (unsigned long long)state.__x[8], (unsigned long long)state.__x[9],
                       (unsigned long long)state.__x[10], (unsigned long long)state.__x[16]);
            Log::error("SyscallHandler", "  x19=0x%llx x20=0x%llx x28=0x%llx",
                       (unsigned long long)state.__x[19], (unsigned long long)state.__x[20],
                       (unsigned long long)state.__x[28]);

            // libminecraftpe load base (the lowest executable segment we found
            // during SVC patching). Saved by patchSVCInstructions for later
            // file-offset computation.
            extern std::atomic<uint64_t> g_libminecraftpe_load_base;
            uint64_t base = g_libminecraftpe_load_base.load(std::memory_order_relaxed);
            if (base) {
                Log::error("SyscallHandler", "  libminecraftpe load_bias=0x%llx, PC offset=0x%llx, LR offset=0x%llx",
                           (unsigned long long)base,
                           (unsigned long long)(state.__pc - base),
                           (unsigned long long)(state.__lr - base));
            }

            // Read 32 bytes around PC for disassembly context.
            uint32_t insns[8] = {0};
            vm_size_t outSize = 0;
            vm_read_overwrite(mach_task_self(),
                              (vm_address_t)(state.__pc - 16),
                              sizeof(insns),
                              (vm_address_t)insns,
                              &outSize);
            Log::error("SyscallHandler", "  code at PC-16..PC+16:");
            for (int i = 0; i < 8; i++) {
                uint64_t addr = state.__pc - 16 + i * 4;
                const char *marker = (addr == state.__pc) ? "  →" : "   ";
                Log::error("SyscallHandler", "  %s 0x%llx: 0x%08x", marker,
                           (unsigned long long)addr, insns[i]);
            }

            // Walk the frame-pointer chain so we get a backtrace into
            // libminecraftpe. ARM64 AAPCS uses x29 (fp) as the frame pointer;
            // each frame stores [prev_fp, prev_lr] at [fp].
            Log::error("SyscallHandler", "  frame-pointer chain:");
            uint64_t fp = state.__fp;
            uint64_t lr = state.__lr;
            for (int frame = 0; frame < 12; frame++) {
                uint64_t lr_off = (base && lr > base) ? (lr - base) : 0;
                Log::error("SyscallHandler", "  #%-2d lr=0x%llx%s%s",
                           frame, (unsigned long long)lr,
                           lr_off ? "  libminecraftpe+0x" : "",
                           lr_off ? "" : "");
                if (lr_off) {
                    Log::error("SyscallHandler", "        offset 0x%llx",
                               (unsigned long long)lr_off);
                }
                if (fp == 0 || (fp & 7)) break;  // unaligned or NULL: stop
                uint64_t frame_data[2] = {0};
                vm_size_t got = 0;
                kern_return_t fkr = vm_read_overwrite(mach_task_self(),
                                                      (vm_address_t)fp,
                                                      sizeof(frame_data),
                                                      (vm_address_t)frame_data,
                                                      &got);
                if (fkr != KERN_SUCCESS || got != sizeof(frame_data)) break;
                uint64_t next_fp = frame_data[0];
                uint64_t next_lr = frame_data[1];
                if (next_fp <= fp) break;  // monotonic check
                fp = next_fp;
                lr = next_lr;
            }

            // Stop the loop: if we KERN_FAILURE the kernel will just resume the
            // thread → it re-faults → we get the exception again. Instead, kill
            // the process cleanly from this handler thread.
            Log::error("SyscallHandler", "Aborting process — unrecoverable fault");
            fflush(stdout); fflush(stderr);
            _exit(134);
        }

        long sysno = state.__x[8];
        long long total = handledCount.fetch_add(1, std::memory_order_relaxed) + 1;
        if (total <= 50 || total == 100 || total == 500 || total == 1000 || total % 10000 == 0) {
            Log::info("SyscallHandler", "Exception handler: syscall %ld at PC=0x%llx (total=%lld)",
                     sysno, (unsigned long long)state.__pc, total);
        }

        long result = handleLinuxSyscall(sysno,
                                         state.__x[0], state.__x[1], state.__x[2],
                                         state.__x[3], state.__x[4], state.__x[5]);
        state.__x[0] = (uint64_t)result;
        // If the kernel already auto-advanced PC past the SVC (EXC_SYSCALL on
        // arm64 macOS), do nothing. Otherwise advance ourselves.
        if (!svc_already_advanced) {
            state.__pc += 4;
        }

        kr = thread_set_state(msg.thread.name,
                             ARM_THREAD_STATE64,
                             (thread_state_t)&state,
                             ARM_THREAD_STATE64_COUNT);
        if (kr != KERN_SUCCESS) {
            Log::error("SyscallHandler", "thread_set_state failed: %d", kr);
        }

        ExceptionReply reply;
        reply.Head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(msg.Head.msgh_bits), 0);
        reply.Head.msgh_size = sizeof(reply);
        reply.Head.msgh_remote_port = msg.Head.msgh_remote_port;
        reply.Head.msgh_local_port = MACH_PORT_NULL;
        reply.Head.msgh_id = msg.Head.msgh_id + 100;
        reply.NDR = NDR_record;
        reply.RetCode = KERN_SUCCESS;
        mr = mach_msg(&reply.Head, MACH_SEND_MSG, sizeof(reply), 0,
                     MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
        if (mr != MACH_MSG_SUCCESS) {
            Log::error("SyscallHandler", "mach_msg reply failed: %d", mr);
        }

        mach_port_deallocate(mach_task_self(), msg.thread.name);
        mach_port_deallocate(mach_task_self(), msg.task.name);
    }

    return nullptr;
}

// Diagnostic SIGSEGV handler to dump real macOS register state
static struct sigaction g_oldSigsegv;
static void diagSigsegvHandler(int sig, siginfo_t *info, void *uctx) {
    ucontext_t *uc = (ucontext_t *)uctx;
    fprintf(stderr, "=== DIAGNOSTIC SIGSEGV ===\n");
    fprintf(stderr, "  si_addr (fault): %p\n", info->si_addr);
    fprintf(stderr, "  si_code: %d\n", info->si_code);
    if (uc && uc->uc_mcontext) {
        auto *ms = uc->uc_mcontext;
        fprintf(stderr, "  PC:  0x%llx\n", (unsigned long long)ms->__ss.__pc);
        fprintf(stderr, "  LR:  0x%llx\n", (unsigned long long)ms->__ss.__lr);
        fprintf(stderr, "  SP:  0x%llx\n", (unsigned long long)ms->__ss.__sp);
        for (int i = 0; i < 29; i++) {
            fprintf(stderr, "  x%d:  0x%llx\n", i, (unsigned long long)ms->__ss.__x[i]);
        }
    }
    fprintf(stderr, "=== END DIAGNOSTIC ===\n");
    // Chain to old handler
    if (g_oldSigsegv.sa_flags & SA_SIGINFO) {
        g_oldSigsegv.sa_sigaction(sig, info, uctx);
    } else if (g_oldSigsegv.sa_handler != SIG_DFL && g_oldSigsegv.sa_handler != SIG_IGN) {
        g_oldSigsegv.sa_handler(sig);
    } else {
        // Reset and re-raise for default handling
        signal(SIGSEGV, SIG_DFL);
        raise(SIGSEGV);
    }
}

void installLinuxSyscallHandler() {
    kern_return_t kr;

    kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &exceptionPort);
    if (kr != KERN_SUCCESS) {
        Log::error("SyscallHandler", "mach_port_allocate failed: %d", kr);
        return;
    }

    kr = mach_port_insert_right(mach_task_self(), exceptionPort, exceptionPort,
                                MACH_MSG_TYPE_MAKE_SEND);
    if (kr != KERN_SUCCESS) {
        Log::error("SyscallHandler", "mach_port_insert_right failed: %d", kr);
        return;
    }

    kr = task_set_exception_ports(mach_task_self(),
                                  EXC_MASK_SYSCALL | EXC_MASK_BAD_INSTRUCTION | EXC_MASK_BAD_ACCESS | EXC_MASK_BREAKPOINT,
                                  exceptionPort,
                                  EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES,
                                  ARM_THREAD_STATE64);
    if (kr != KERN_SUCCESS) {
        Log::error("SyscallHandler", "task_set_exception_ports failed: %d", kr);
        return;
    }

    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int ret = pthread_create(&thread, &attr, exceptionHandlerThread, nullptr);
    pthread_attr_destroy(&attr);

    if (ret != 0) {
        Log::error("SyscallHandler", "pthread_create failed: %d", ret);
        return;
    }

    Log::info("SyscallHandler", "Linux syscall handler installed (Mach exception port)");
}

#endif // __aarch64__
#endif // __APPLE__
