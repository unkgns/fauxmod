/* wasi_preview1.cpp - thread-safe WASI preview1 subset with 64 KiB read-ahead.
 * SPDX-License-Identifier: MIT
 */
#include "core_internal.hpp"

#include <algorithm>
#include <atomic>
#include <errno.h>
#include <fcntl.h>
#include <iterator>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace {

constexpr int32_t WASI_ESUCCESS     = 0;
constexpr int32_t WASI_EACCES       = 2;
constexpr int32_t WASI_EBADF        = 8;
constexpr int32_t WASI_EEXIST       = 20;
constexpr int32_t WASI_EFAULT       = 21;
constexpr int32_t WASI_EINVAL       = 28;
constexpr int32_t WASI_EIO          = 29;
constexpr int32_t WASI_EISDIR       = 31;
constexpr int32_t WASI_ENAMETOOLONG = 37;
constexpr int32_t WASI_ENOENT       = 44;
constexpr int32_t WASI_ENOSPC       = 51;
constexpr int32_t WASI_ENOTDIR      = 54;
constexpr int32_t WASI_ENOTSUP      = 58;
constexpr int32_t WASI_EOVERFLOW    = 61;
constexpr int32_t WASI_EROFS        = 69;

constexpr uint8_t WASI_FILETYPE_UNKNOWN          = 0;
constexpr uint8_t WASI_FILETYPE_CHARACTER_DEVICE = 2;
constexpr uint8_t WASI_FILETYPE_DIRECTORY        = 3;
constexpr uint8_t WASI_FILETYPE_REGULAR_FILE     = 4;

constexpr uint8_t WASI_PREOPENTYPE_DIR = 0;

constexpr uint32_t WASI_CLOCK_REALTIME = 0;

constexpr uint32_t WASI_WHENCE_SET = 0;
constexpr uint32_t WASI_WHENCE_CUR = 1;
constexpr uint32_t WASI_WHENCE_END = 2;

constexpr uint16_t WASI_FDFLAG_APPEND   = 0x0001;
constexpr uint32_t WASI_OFLAG_CREAT     = 0x0001;
constexpr uint32_t WASI_OFLAG_DIRECTORY = 0x0002;
constexpr uint32_t WASI_OFLAG_EXCL      = 0x0004;
constexpr uint32_t WASI_OFLAG_TRUNC     = 0x0008;

constexpr uint64_t WASI_RIGHTS_ALL  = 0x003fffffffffffffull;
constexpr int WASI_FD_STDIN         = 0;
constexpr int WASI_FD_STDOUT        = 1;
constexpr int WASI_FD_STDERR        = 2;
constexpr int WASI_FD_PREOPEN       = 3;
constexpr int WASI_FD_FIRST_DYNAMIC = 4;
constexpr int WASI_MAX_FDS          = 64;
constexpr size_t WASI_PATH_MAX      = 1024;
constexpr uint32_t WASI_READAHEAD   = 65536u;
constexpr uint64_t WASI_NS_PER_SEC  = 1000000000ull;
constexpr double WASI_NS_PER_MS     = 1000000.0;
constexpr uint64_t kPrngSeedMix     = 0x9e3779b97f4a7c15ull;

/* WASI preview1 ABI structs (wasm32 little-endian layout) */
struct WasiIovec {
    uint32_t buf;
    uint32_t len;
};
static_assert(sizeof(WasiIovec) == 8);

struct WasiFdStat {
    uint8_t fs_filetype           = 0;
    uint8_t pad0                  = 0;
    uint16_t fs_flags             = 0;
    uint32_t pad1                 = 0;
    uint64_t fs_rights_base       = 0;
    uint64_t fs_rights_inheriting = 0;
};
static_assert(sizeof(WasiFdStat) == 24);

struct WasiPreStat {
    uint8_t tag = 0;
    uint8_t pad[3] {};
    uint32_t pr_name_len = 0;
};
static_assert(sizeof(WasiPreStat) == 8);

struct WasiFilestat {
    uint64_t dev     = 0;
    uint64_t ino     = 0;
    uint8_t filetype = 0;
    uint8_t pad[7] {};
    uint64_t nlink = 0;
    uint64_t size  = 0;
    uint64_t atim  = 0;
    uint64_t mtim  = 0;
    uint64_t ctim  = 0;
};
static_assert(sizeof(WasiFilestat) == 64);

struct WasiFdEntry {
    bool used          = false;
    int host_fd        = 0;
    bool is_dir        = false;
    bool is_preopen    = false;
    bool append        = false;
    uint64_t position  = 0;
    bool is_reg        = false;
    bool buffering     = false;
    uint8_t* rbuf      = nullptr;
    uint32_t rbuf_cap  = 0;
    uint32_t rbuf_len  = 0;
    uint32_t rbuf_off  = 0;
    uint64_t rbuf_base = 0;
    bool rbuf_valid    = false;
    bool rbuf_eof      = false;
    char path[WASI_PATH_MAX] {};
};

struct WasiIoStats {
    std::atomic<uint64_t> read_calls { 0 };
    std::atomic<uint64_t> read_bytes { 0 };
    std::atomic<uint64_t> host_reads { 0 };
    std::atomic<uint64_t> buffer_fills { 0 };
    std::atomic<uint64_t> buffered_bytes { 0 };
    std::atomic<uint64_t> seeks { 0 };
    std::atomic<uint64_t> tells { 0 };

    void reset() noexcept
    {
        read_calls.store(0, std::memory_order_relaxed);
        read_bytes.store(0, std::memory_order_relaxed);
        host_reads.store(0, std::memory_order_relaxed);
        buffer_fills.store(0, std::memory_order_relaxed);
        buffered_bytes.store(0, std::memory_order_relaxed);
        seeks.store(0, std::memory_order_relaxed);
        tells.store(0, std::memory_order_relaxed);
    }
};

WasiFdEntry g_fds[WASI_MAX_FDS];
bool g_reserved[WASI_MAX_FDS] {};
std::atomic<bool> g_fds_ready { false };
WasiIoStats g_stats {};
faux::Mutex g_table_lock;
faux::Mutex g_fd_locks[WASI_MAX_FDS];

#define WASI_STAT_ADD(field, n) \
    g_stats.field.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed)

int32_t WasiErrno(int e)
{
    switch (e) {
    case 0:       return WASI_ESUCCESS;
    case EACCES:  return WASI_EACCES;
    case EBADF:   return WASI_EBADF;
    case EEXIST:  return WASI_EEXIST;
    case EFAULT:  return WASI_EFAULT;
    case EINVAL:  return WASI_EINVAL;
    case EIO:     return WASI_EIO;
    case EISDIR:  return WASI_EISDIR;
    case ENOENT:  return WASI_ENOENT;
    case ENOSPC:  return WASI_ENOSPC;
    case ENOTDIR: return WASI_ENOTDIR;
    case ENOTSUP: return WASI_ENOTSUP;
    case EROFS:   return WASI_EROFS;
    default:      return WASI_EIO;
    }
}

void WasiInit()
{
    if (g_fds_ready.load(std::memory_order_acquire)) return;
    faux::LockGuard lk(g_table_lock);
    if (g_fds_ready.load(std::memory_order_relaxed)) return;

    for (auto& f : g_fds) f = {};
    for (auto& r : g_reserved) r = false;
    for (int i = 0; i < WASI_FD_FIRST_DYNAMIC; i++) g_reserved[i] = true;
    for (int i = WASI_FD_STDIN; i <= WASI_FD_STDERR; i++) {
        g_fds[i] = { .used = true, .host_fd = i };
    }
    g_fds[WASI_FD_PREOPEN] = {
        .used       = true,
        .host_fd    = -1,
        .is_dir     = true,
        .is_preopen = true,
        .path       = "/",
    };
    g_fds_ready.store(true, std::memory_order_release);
}

int WasiAllocFd()
{
    faux::LockGuard lk(g_table_lock);
    for (int i = WASI_FD_FIRST_DYNAMIC; i < WASI_MAX_FDS; i++) {
        if (!g_reserved[i]) {
            g_reserved[i] = true;
            return i;
        }
    }
    return -1;
}

void WasiReleaseFd(int n)
{
    faux::LockGuard lk(g_table_lock);
    g_reserved[n] = false;
}

bool WasiFdInRange(uint32_t fd) { return fd < static_cast<uint32_t>(WASI_MAX_FDS); }

WasiFdEntry* WasiFd(int fd)
{
    if (fd < 0 || fd >= WASI_MAX_FDS || !g_fds[fd].used) return nullptr;
    return &g_fds[fd];
}

void WasiBufDrop(WasiFdEntry* e)
{
    e->rbuf_valid = false;
    e->rbuf_eof   = false;
    e->rbuf_len   = 0;
    e->rbuf_off   = 0;
}

void WasiBufFree(WasiFdEntry* e)
{
    free(e->rbuf);
    e->rbuf     = nullptr;
    e->rbuf_cap = 0;
    WasiBufDrop(e);
}

ssize_t WasiHostReadAt(WasiFdEntry* e, void* dst, uint32_t want)
{
    if (lseek(e->host_fd, static_cast<off_t>(e->position), SEEK_SET) < 0) return -1;
    WASI_STAT_ADD(host_reads, 1);
    ssize_t got = read(e->host_fd, dst, want);
    if (got > 0) e->position += static_cast<uint64_t>(got);
    return got;
}

ssize_t WasiReadBuffered(WasiFdEntry* e, void* dst, uint32_t want)
{
    uint32_t done = 0;
    if (!e->rbuf) {
        e->rbuf = static_cast<uint8_t*>(malloc(WASI_READAHEAD));
        if (e->rbuf) e->rbuf_cap = WASI_READAHEAD;
        else e->buffering = false;
    }
    if (!e->buffering) return WasiHostReadAt(e, dst, want);

    while (done < want) {
        uint32_t avail = 0;
        if (e->rbuf_valid && e->position >= e->rbuf_base &&
            e->position <= e->rbuf_base + e->rbuf_len) {
            e->rbuf_off = static_cast<uint32_t>(e->position - e->rbuf_base);
            avail       = e->rbuf_len - e->rbuf_off;
        }
        if (avail == 0) {
            if (e->rbuf_eof && e->position >= e->rbuf_base + e->rbuf_len)
                return static_cast<ssize_t>(done);
            if (lseek(e->host_fd, static_cast<off_t>(e->position), SEEK_SET) < 0)
                return done ? static_cast<ssize_t>(done) : -1;
            WASI_STAT_ADD(host_reads, 1);
            ssize_t filled = read(e->host_fd, e->rbuf, e->rbuf_cap);
            if (filled < 0) return done ? static_cast<ssize_t>(done) : -1;
            e->rbuf_base  = e->position;
            e->rbuf_len   = static_cast<uint32_t>(filled);
            e->rbuf_off   = 0;
            e->rbuf_valid = (filled > 0);
            e->rbuf_eof   = (static_cast<uint32_t>(filled) < e->rbuf_cap);
            WASI_STAT_ADD(buffer_fills, 1);
            avail = e->rbuf_len;
            if (filled == 0) return static_cast<ssize_t>(done);
        }
        uint32_t take = std::min(want - done, avail);
        memcpy(static_cast<uint8_t*>(dst) + done, e->rbuf + e->rbuf_off, take);
        e->rbuf_off += take;
        e->position += take;
        done        += take;
        WASI_STAT_ADD(buffered_bytes, take);
    }
    return static_cast<ssize_t>(done);
}

/* Resolves guest paths relative to fs_root (a path prefix for host bank
 * lookups, not a chroot/sandbox; guest code is trusted vendor FMOD). */
int32_t WasiResolvePath(int dirfd, const char* in, uint32_t in_len, char* out, size_t cap)
{
    char relbuf[WASI_PATH_MAX];
    WasiInit();
    if (!in || in_len == 0) return WASI_EINVAL;
    if (in_len >= sizeof(relbuf)) return WASI_ENAMETOOLONG;
    if (dirfd < 0 || !WasiFdInRange(static_cast<uint32_t>(dirfd))) return WASI_EBADF;

    WasiFdEntry* d = nullptr;
    {
        faux::LockGuard lk(g_fd_locks[dirfd]);
        d = WasiFd(dirfd);
    }
    if (!d) return WASI_EBADF;

    if (memchr(in, '\0', in_len) != nullptr) return WASI_EINVAL;
    memcpy(relbuf, in, in_len);
    relbuf[in_len]  = '\0';
    const char* rel = relbuf;

    while (rel[0] == '/') rel++;
    if (rel[0] == '.' && rel[1] == '/') {
        rel += 2;
        while (rel[0] == '/') rel++;
    }

    if (faux::FsRootLen() > 0) {
        if (snprintf(out, cap, "%s/%s", faux::FsRoot(), rel) >= static_cast<int>(cap))
            return WASI_ENAMETOOLONG;
    } else {
        if (snprintf(out, cap, "/%s", rel) >= static_cast<int>(cap))
            return WASI_ENAMETOOLONG;
        if (rel[0] != '\0' && access(out, F_OK) != 0 && access(rel, F_OK) == 0) {
            if (snprintf(out, cap, "%s", rel) >= static_cast<int>(cap))
                return WASI_ENAMETOOLONG;
        }
    }
    return WASI_ESUCCESS;
}

void* WasiAppPtr(wasm_exec_env_t env, uint32_t off, uint32_t size)
{
#ifdef WASI_TEST_APP_PTR
    if (!env) return WASI_TEST_APP_PTR(off, size);
#endif
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    if (!inst || !wasm_runtime_validate_app_addr(inst, off, size)) {
        if (inst) wasm_runtime_clear_exception(inst);
        return nullptr;
    }
    return wasm_runtime_addr_app_to_native(inst, off);
}

int32_t wasi_args_get(wasm_exec_env_t, void*, void*) { return WASI_ESUCCESS; }

int32_t wasi_args_sizes_get(wasm_exec_env_t, uint32_t* argc, uint32_t* plen)
{
    if (!argc || !plen) return WASI_EFAULT;
    *argc = 0;
    *plen = 0;
    return WASI_ESUCCESS;
}

int32_t wasi_environ_get(wasm_exec_env_t, void*, void*) { return WASI_ESUCCESS; }

int32_t wasi_environ_sizes_get(wasm_exec_env_t, uint32_t* a, uint32_t* b)
{
    if (!a || !b) return WASI_EFAULT;
    *a = 0;
    *b = 0;
    return WASI_ESUCCESS;
}

int32_t wasi_fd_close(wasm_exec_env_t, uint32_t fd)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    int32_t r = WASI_ESUCCESS;
    {
        faux::LockGuard lk(g_fd_locks[fd]);
        WasiFdEntry* e = WasiFd(static_cast<int>(fd));
        if (!e) {
            r = WASI_EBADF;
        } else if (e->is_preopen) {
            r = WASI_ENOTSUP;
        } else {
            if (e->host_fd > WASI_FD_STDERR) close(e->host_fd);
            WasiBufFree(e);
            *e = {};
        }
    }
    if (r == WASI_ESUCCESS) WasiReleaseFd(static_cast<int>(fd));
    return r;
}

int32_t wasi_fd_fdstat_get(wasm_exec_env_t, uint32_t fd, void* out)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    faux::LockGuard lk(g_fd_locks[fd]);
    WasiFdEntry* e = WasiFd(static_cast<int>(fd));
    if (!e) return WASI_EBADF;
    if (!out) return WASI_EFAULT;
    uint8_t ftype = WASI_FILETYPE_UNKNOWN;
    struct stat st {};
    if (e->host_fd <= WASI_FD_STDERR && !e->is_preopen) {
        ftype = WASI_FILETYPE_CHARACTER_DEVICE;
    } else if (e->is_preopen || e->is_dir) {
        ftype = WASI_FILETYPE_DIRECTORY;
    } else if (e->host_fd >= 0 && fstat(e->host_fd, &st) == 0) {
        ftype =
            S_ISDIR(st.st_mode) ? WASI_FILETYPE_DIRECTORY : WASI_FILETYPE_REGULAR_FILE;
    }

    WasiFdStat fdstat {
        .fs_filetype          = ftype,
        .fs_flags             = static_cast<uint16_t>(e->append ? WASI_FDFLAG_APPEND : 0),
        .fs_rights_base       = WASI_RIGHTS_ALL,
        .fs_rights_inheriting = WASI_RIGHTS_ALL,
    };
    memcpy(out, &fdstat, sizeof(fdstat));
    return WASI_ESUCCESS;
}

int32_t wasi_fd_fdstat_set_flags(wasm_exec_env_t, uint32_t fd, uint32_t)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    faux::LockGuard lk(g_fd_locks[fd]);
    return WasiFd(static_cast<int>(fd)) ? WASI_ESUCCESS : WASI_EBADF;
}

int32_t wasi_fd_prestat_get(wasm_exec_env_t, uint32_t fd, void* out)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    if (!out) return WASI_EFAULT;
    faux::LockGuard lk(g_fd_locks[fd]);
    WasiFdEntry* e = WasiFd(static_cast<int>(fd));
    if (!e || !e->is_preopen) return WASI_EBADF;
    WasiPreStat prestat {
        .tag         = WASI_PREOPENTYPE_DIR,
        .pr_name_len = static_cast<uint32_t>(strlen(e->path)),
    };
    memcpy(out, &prestat, sizeof(prestat));
    return WASI_ESUCCESS;
}

int32_t
wasi_fd_prestat_dir_name(wasm_exec_env_t, uint32_t fd, char* dst, uint32_t dst_len)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    if (!dst) return WASI_EFAULT;
    faux::LockGuard lk(g_fd_locks[fd]);
    WasiFdEntry* e = WasiFd(static_cast<int>(fd));
    if (!e || !e->is_preopen) return WASI_EBADF;
    size_t plen = strlen(e->path);
    if (dst_len < plen) return WASI_ENAMETOOLONG;
    memcpy(dst, e->path, plen);
    return WASI_ESUCCESS;
}

int32_t wasi_fd_read(
    wasm_exec_env_t env, uint32_t fd, uint8_t* iovs, uint32_t iovs_len, uint32_t* nread
)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    if (!nread || (!iovs && iovs_len > 0)) return WASI_EFAULT;
    faux::LockGuard lk(g_fd_locks[fd]);
    WasiFdEntry* e = WasiFd(static_cast<int>(fd));
    if (!e || e->host_fd < 0) return WASI_EBADF;
    if (e->is_dir) return WASI_EISDIR;
    WASI_STAT_ADD(read_calls, 1);
    uint32_t total = 0;
    for (uint32_t i = 0; i < iovs_len; i++) {
        WasiIovec iov {};
        memcpy(&iov, iovs + i * sizeof(WasiIovec), sizeof(iov));
        if (iov.len == 0) continue;
        void* dst = WasiAppPtr(env, iov.buf, iov.len);
        if (!dst) return WASI_EFAULT;
        ssize_t got = 0;
        if (e->is_reg) {
            if (iov.len >= WASI_READAHEAD) {
                got = WasiHostReadAt(e, dst, iov.len);
            } else {
                got = WasiReadBuffered(e, dst, iov.len);
            }
        } else {
            got = read(e->host_fd, dst, iov.len);
        }
        if (got < 0) {
            int err = errno;
            if (total > 0) {
                *nread = total;
                return WASI_ESUCCESS;
            }
            return WasiErrno(err);
        }
        total += static_cast<uint32_t>(got);
        if (static_cast<uint32_t>(got) < iov.len) break;
    }
    WASI_STAT_ADD(read_bytes, total);
    *nread = total;
    return WASI_ESUCCESS;
}

int32_t wasi_fd_write(
    wasm_exec_env_t env, uint32_t fd, uint8_t* iovs, uint32_t iovs_len, uint32_t* nwritten
)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    if (!nwritten || (!iovs && iovs_len > 0)) return WASI_EFAULT;
    faux::LockGuard lk(g_fd_locks[fd]);
    WasiFdEntry* e = WasiFd(static_cast<int>(fd));
    if (!e || e->host_fd < 0) return WASI_EBADF;
    uint32_t total = 0;
    for (uint32_t i = 0; i < iovs_len; i++) {
        WasiIovec iov {};
        memcpy(&iov, iovs + i * sizeof(WasiIovec), sizeof(iov));
        if (iov.len == 0) continue;
        const void* src = WasiAppPtr(env, iov.buf, iov.len);
        if (!src) return WASI_EFAULT;
        if (e->host_fd == WASI_FD_STDOUT || e->host_fd == WASI_FD_STDERR) {
            faux::Log(
                faux::kLogInfo, "wasi fd%u: %.*s", fd, static_cast<int>(iov.len),
                static_cast<const char*>(src)
            );
            total += iov.len;
            continue;
        }
        if (!faux::FsWritable()) return WASI_EROFS;
        WasiBufDrop(e);
        if (e->is_reg && !e->append) {
            lseek(e->host_fd, static_cast<off_t>(e->position), SEEK_SET);
        }
        ssize_t put = write(e->host_fd, src, iov.len);
        if (put < 0) return WasiErrno(errno);
        if (e->is_reg) {
            if (e->append) {
                off_t cur = lseek(e->host_fd, 0, SEEK_CUR);
                if (cur >= 0) e->position = static_cast<uint64_t>(cur);
            } else {
                e->position += static_cast<uint64_t>(put);
            }
        }
        total += static_cast<uint32_t>(put);
        if (static_cast<uint32_t>(put) < iov.len) break;
    }
    *nwritten = total;
    return WASI_ESUCCESS;
}

int32_t wasi_fd_seek(
    wasm_exec_env_t, uint32_t fd, int64_t offset, uint32_t whence, uint64_t* newoff
)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    if (!newoff) return WASI_EFAULT;
    faux::LockGuard lk(g_fd_locks[fd]);
    WasiFdEntry* e = WasiFd(static_cast<int>(fd));
    if (!e || e->host_fd < 0 || e->is_dir) return WASI_EBADF;
    WASI_STAT_ADD(seeks, 1);
    int64_t base = 0;
    if (whence == WASI_WHENCE_SET) {
        base = 0;
    } else if (whence == WASI_WHENCE_CUR) {
        base = static_cast<int64_t>(e->position);
    } else if (whence == WASI_WHENCE_END) {
        struct stat st {};
        if (fstat(e->host_fd, &st) != 0) return WasiErrno(errno);
        base = static_cast<int64_t>(st.st_size);
    } else {
        return WASI_EINVAL;
    }
    int64_t target = 0;
    if (__builtin_add_overflow(base, offset, &target) || target < 0) return WASI_EINVAL;
    e->position = static_cast<uint64_t>(target);
    *newoff     = e->position;
    return WASI_ESUCCESS;
}

int32_t wasi_fd_tell(wasm_exec_env_t, uint32_t fd, uint64_t* out)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    if (!out) return WASI_EFAULT;
    faux::LockGuard lk(g_fd_locks[fd]);
    WasiFdEntry* e = WasiFd(static_cast<int>(fd));
    if (!e || e->host_fd < 0 || e->is_dir) return WASI_EBADF;
    WASI_STAT_ADD(tells, 1);
    *out = e->position;
    return WASI_ESUCCESS;
}

void FillWasiFilestat(const struct stat& st, void* out)
{
    uint64_t mt = static_cast<uint64_t>(st.st_mtime) * WASI_NS_PER_SEC;
    WasiFilestat fs {
        .dev      = static_cast<uint64_t>(st.st_dev),
        .ino      = static_cast<uint64_t>(st.st_ino),
        .filetype = S_ISDIR(st.st_mode) ? WASI_FILETYPE_DIRECTORY
                  : S_ISREG(st.st_mode) ? WASI_FILETYPE_REGULAR_FILE
                                        : WASI_FILETYPE_UNKNOWN,
        .nlink    = static_cast<uint64_t>(st.st_nlink),
        .size     = st.st_size >= 0 ? static_cast<uint64_t>(st.st_size) : 0ull,
        .atim     = mt,
        .mtim     = mt,
        .ctim     = mt,
    };
    memcpy(out, &fs, sizeof(fs));
}

int32_t wasi_fd_filestat_get(wasm_exec_env_t, uint32_t fd, void* out)
{
    WasiInit();
    if (!WasiFdInRange(fd)) return WASI_EBADF;
    if (!out) return WASI_EFAULT;
    faux::LockGuard lk(g_fd_locks[fd]);
    WasiFdEntry* e = WasiFd(static_cast<int>(fd));
    if (!e) return WASI_EBADF;
    struct stat st {};
    if (e->is_preopen) {
        const char* root = faux::FsRootLen() ? faux::FsRoot() : "/";
        if (stat(root, &st) != 0) return WasiErrno(errno);
    } else if (fstat(e->host_fd, &st) != 0) {
        return WasiErrno(errno);
    }
    FillWasiFilestat(st, out);
    return WASI_ESUCCESS;
}

int32_t wasi_path_filestat_get(
    wasm_exec_env_t, uint32_t dirfd, uint32_t, const char* path, uint32_t path_len,
    void* out
)
{
    char host_path[WASI_PATH_MAX];
    if (!out) return WASI_EFAULT;
    int32_t rc = WasiResolvePath(
        static_cast<int>(dirfd), path, path_len, host_path, sizeof(host_path)
    );
    if (rc != WASI_ESUCCESS) return rc;
    struct stat st {};
    if (stat(host_path, &st) != 0) return WasiErrno(errno);
    FillWasiFilestat(st, out);
    return WASI_ESUCCESS;
}

int32_t wasi_path_open(
    wasm_exec_env_t, uint32_t dirfd, uint32_t, const char* path, uint32_t path_len,
    uint32_t oflags, uint64_t, uint64_t, uint32_t fdflags, uint32_t* out_fd
)
{
    char host_path[WASI_PATH_MAX];
    if (!out_fd) return WASI_EFAULT;
    int32_t rc = WasiResolvePath(
        static_cast<int>(dirfd), path, path_len, host_path, sizeof(host_path)
    );
    if (rc != WASI_ESUCCESS) return rc;

    bool want_write = (oflags & (WASI_OFLAG_CREAT | WASI_OFLAG_TRUNC)) != 0 ||
                      (fdflags & WASI_FDFLAG_APPEND) != 0;
    if (want_write && !faux::FsWritable()) return WASI_EROFS;

    int flags = want_write ? O_RDWR : O_RDONLY;
    if (oflags & WASI_OFLAG_CREAT) flags |= O_CREAT;
    if (oflags & WASI_OFLAG_EXCL) flags |= O_EXCL;
    if (oflags & WASI_OFLAG_TRUNC) flags |= O_TRUNC;
#ifdef O_DIRECTORY
    if (oflags & WASI_OFLAG_DIRECTORY) flags |= O_DIRECTORY;
#endif
    if (fdflags & WASI_FDFLAG_APPEND) flags |= O_APPEND;

    int hfd = open(host_path, flags, 0644);
    if (hfd < 0) return WasiErrno(errno);

    struct stat st {};
    if (fstat(hfd, &st) != 0) {
        int err = errno;
        close(hfd);
        return WasiErrno(err);
    }
    if ((oflags & WASI_OFLAG_DIRECTORY) && !S_ISDIR(st.st_mode)) {
        close(hfd);
        return WASI_ENOTDIR;
    }

    int slot = WasiAllocFd();
    if (slot < 0) {
        close(hfd);
        return WASI_ENOSPC;
    }
    {
        faux::LockGuard lk(g_fd_locks[slot]);
        WasiFdEntry* e = &g_fds[slot];
        bool is_reg    = S_ISREG(st.st_mode);
        *e             = {
                        .used      = true,
                        .host_fd   = hfd,
                        .is_dir    = S_ISDIR(st.st_mode),
                        .append    = (fdflags & WASI_FDFLAG_APPEND) != 0,
                        .is_reg    = is_reg,
                        .buffering = is_reg && !want_write,
        };
        snprintf(e->path, sizeof(e->path), "%s", host_path);
    }

    *out_fd = static_cast<uint32_t>(slot);
    return WASI_ESUCCESS;
}

int32_t wasi_clock_time_get(wasm_exec_env_t, uint32_t clk_id, uint64_t, uint64_t* out)
{
    if (!out) return WASI_EFAULT;
    if (clk_id == WASI_CLOCK_REALTIME) {
        struct timespec ts {};
        clock_gettime(CLOCK_REALTIME, &ts);
        *out = static_cast<uint64_t>(ts.tv_sec) * WASI_NS_PER_SEC +
               static_cast<uint64_t>(ts.tv_nsec);
    } else {
        *out = static_cast<uint64_t>(faux::NowMs() * WASI_NS_PER_MS);
    }
    return WASI_ESUCCESS;
}

int32_t wasi_random_get(wasm_exec_env_t, uint8_t* buf, uint32_t len)
{
    if (!buf && len > 0) return WASI_EFAULT;
    static std::atomic<uint64_t> g_prng_seq { 0 };
    uint64_t seq = g_prng_seq.fetch_add(1ull, std::memory_order_relaxed) + 1ull;
    uint64_t state = faux::NowTicks() ^ (seq * 0x9e3779b97f4a7c15ull) ^ kPrngSeedMix;
    for (uint32_t i = 0; i < len; i++) {
        /* SplitMix64 */
        state     += 0x9e3779b97f4a7c15ull;
        uint64_t z = state;
        z          = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z          = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        z         ^= (z >> 31);
        buf[i]     = static_cast<uint8_t>(z & 0xffu);
    }
    return WASI_ESUCCESS;
}

int32_t wasi_sched_yield(wasm_exec_env_t)
{
    sched_yield();
    return WASI_ESUCCESS;
}

int32_t wasi_poll_oneoff(wasm_exec_env_t, void*, void*, uint32_t, uint32_t* nevents)
{
    if (nevents) *nevents = 0;
    return WASI_ENOTSUP;
}

void wasi_proc_exit(wasm_exec_env_t env, uint32_t code)
{
    faux::Log(faux::kLogError, "guest called proc_exit(%u)", code);
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    if (inst) wasm_runtime_set_exception(inst, "wasi proc_exit");
}

NativeSymbol g_wasi_symbols[] = {
    { "args_get",            (void*)wasi_args_get,            "(**)i",        nullptr },
    { "args_sizes_get",      (void*)wasi_args_sizes_get,      "(**)i",        nullptr },
    { "environ_get",         (void*)wasi_environ_get,         "(**)i",        nullptr },
    { "environ_sizes_get",   (void*)wasi_environ_sizes_get,   "(**)i",        nullptr },
    { "fd_close",            (void*)wasi_fd_close,            "(i)i",         nullptr },
    { "fd_fdstat_get",       (void*)wasi_fd_fdstat_get,       "(i*)i",        nullptr },
    { "fd_fdstat_set_flags", (void*)wasi_fd_fdstat_set_flags, "(ii)i",        nullptr },
    { "fd_prestat_get",      (void*)wasi_fd_prestat_get,      "(i*)i",        nullptr },
    { "fd_prestat_dir_name", (void*)wasi_fd_prestat_dir_name, "(i*~)i",       nullptr },
    { "fd_read",             (void*)wasi_fd_read,             "(i*i*)i",      nullptr },
    { "fd_write",            (void*)wasi_fd_write,            "(i*i*)i",      nullptr },
    { "fd_seek",             (void*)wasi_fd_seek,             "(iIi*)i",      nullptr },
    { "fd_tell",             (void*)wasi_fd_tell,             "(i*)i",        nullptr },
    { "fd_filestat_get",     (void*)wasi_fd_filestat_get,     "(i*)i",        nullptr },
    { "path_filestat_get",   (void*)wasi_path_filestat_get,   "(ii*~*)i",     nullptr },
    { "path_open",           (void*)wasi_path_open,           "(ii*~iIIi*)i", nullptr },
    { "clock_time_get",      (void*)wasi_clock_time_get,      "(iI*)i",       nullptr },
    { "random_get",          (void*)wasi_random_get,          "(*~)i",        nullptr },
    { "sched_yield",         (void*)wasi_sched_yield,         "()i",          nullptr },
    { "poll_oneoff",         (void*)wasi_poll_oneoff,         "(**i*)i",      nullptr },
    { "proc_exit",           (void*)wasi_proc_exit,           "(i)",          nullptr },
};

} // namespace

namespace faux {

void WasiRegister()
{
    WasiInit();
    if (!wasm_runtime_register_natives(
            "wasi_snapshot_preview1", g_wasi_symbols,
            static_cast<uint32_t>(std::size(g_wasi_symbols))
        )) {
        Log(kLogError, "failed to register wasi_snapshot_preview1 imports");
    }
}

void WasiReset()
{
    LockGuard tlk(g_table_lock);
    for (int i = 0; i < WASI_MAX_FDS; i++) {
        LockGuard flk(g_fd_locks[i]);
        if (g_fds[i].used && !g_fds[i].is_preopen && g_fds[i].host_fd > WASI_FD_STDERR)
            close(g_fds[i].host_fd);
        free(g_fds[i].rbuf);
        g_fds[i]      = {};
        g_reserved[i] = false;
    }
    const uint64_t read_calls = g_stats.read_calls.load(std::memory_order_relaxed);
    if (read_calls) {
        Log(kLogInfo,
            "wasi io: reads=%llu bytes=%llu host_reads=%llu fills=%llu "
            "buffered=%llu seeks=%llu tells=%llu",
            static_cast<unsigned long long>(read_calls),
            static_cast<unsigned long long>(
                g_stats.read_bytes.load(std::memory_order_relaxed)
            ),
            static_cast<unsigned long long>(
                g_stats.host_reads.load(std::memory_order_relaxed)
            ),
            static_cast<unsigned long long>(
                g_stats.buffer_fills.load(std::memory_order_relaxed)
            ),
            static_cast<unsigned long long>(
                g_stats.buffered_bytes.load(std::memory_order_relaxed)
            ),
            static_cast<unsigned long long>(
                g_stats.seeks.load(std::memory_order_relaxed)
            ),
            static_cast<unsigned long long>(
                g_stats.tells.load(std::memory_order_relaxed)
            ));
    }
    g_stats.reset();
    g_fds_ready.store(false, std::memory_order_release);
}

int ReadHostFileAll(const char* path, void** out_buf, uint32_t* out_len)
{
    char full[WASI_PATH_MAX];
    if (!path || !out_buf || !out_len) return -1;

    if (FsRootLen() > 0 && path[0] == '/')
        snprintf(full, sizeof(full), "%s%s", FsRoot(), path);
    else snprintf(full, sizeof(full), "%s", path);

    FILE* f = fopen(full, "rb");
    if (!f) return -1;

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return -1;
    }

    void* buf = malloc(static_cast<size_t>(sz));
    if (!buf || fread(buf, 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
        fclose(f);
        free(buf);
        return -1;
    }
    fclose(f);

    *out_buf = buf;
    *out_len = static_cast<uint32_t>(sz);
    return 0;
}

#ifdef FAUXMOD_DIAG
WasiDiagStats GetWasiDiagStats()
{
    return {
        .read_calls     = g_stats.read_calls.load(std::memory_order_relaxed),
        .read_bytes     = g_stats.read_bytes.load(std::memory_order_relaxed),
        .host_reads     = g_stats.host_reads.load(std::memory_order_relaxed),
        .buffer_fills   = g_stats.buffer_fills.load(std::memory_order_relaxed),
        .buffered_bytes = g_stats.buffered_bytes.load(std::memory_order_relaxed),
        .seeks          = g_stats.seeks.load(std::memory_order_relaxed),
    };
}
#endif

} // namespace faux
