/* wasi_read_test.cpp - white-box unit test for thread-safe WASI 64 KiB read-ahead.
 * SPDX-License-Identifier: MIT
 */
#include <stdint.h>

static void* test_app_ptr(uint32_t off, uint32_t size);
#define WASI_TEST_APP_PTR(off, size) test_app_ptr((off), (size))
#include "../src/core/wasi_preview1.cpp"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace {

constexpr int kConcThreads = 8, kConcRounds = 20;

int g_checks = 0, g_failures = 0, g_shared_fd = -1;
uint8_t* g_content = nullptr;
size_t g_size      = 0;
char g_path[64] {};
int g_conc_bad[kConcThreads] {};
__thread uint8_t* g_conc_dst = nullptr;

void check(bool ok, const char* what, long long detail = 0)
{
    g_checks++;
    printf("%s %-58s (%lld)\n", ok ? "ok  " : "FAIL", what, detail);
    if (!ok) g_failures++;
}

int open_wasi_fd(bool with_lock)
{
    int hfd = open(g_path, O_RDONLY), nfd = WasiAllocFd();
    if (hfd < 0 || nfd < 0) exit(2);
    auto init = [&] {
        g_fds[nfd] = { .used = true, .host_fd = hfd, .is_reg = true, .buffering = true };
        snprintf(g_fds[nfd].path, sizeof(g_fds[nfd].path), "%s", g_path);
    };
    if (with_lock) {
        faux::LockGuard lk(g_fd_locks[nfd]);
        init();
    } else init();
    return nfd;
}

uint32_t conc_read(int fd, uint8_t* dst, uint32_t want)
{
    uint32_t iov[2] = { 0, want }, got = 0;
    g_conc_dst = dst;
    return wasi_fd_read(
               nullptr, static_cast<uint32_t>(fd), reinterpret_cast<uint8_t*>(iov), 1,
               &got
           ) == WASI_ESUCCESS
             ? got
             : 0;
}

void* conc_own_fd(void* arg)
{
    int id    = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    auto* buf = static_cast<uint8_t*>(malloc(16384));
    for (int r = 0; r < kConcRounds && !g_conc_bad[id]; r++) {
        int fd       = open_wasi_fd(true);
        uint64_t off = 0, pos = 0;
        for (unsigned step = 0; pos < g_size;) {
            uint32_t want = static_cast<uint32_t>(
                1 + ((pos * 7919 + static_cast<uint64_t>(id) * 104729) % 9000)
            );
            uint32_t got = conc_read(fd, buf, want);
            if (!got) {
                g_conc_bad[id] |= 1;
                break;
            }
            if (memcmp(buf, g_content + pos, got) != 0) {
                g_conc_bad[id] |= 2;
                break;
            }
            pos += got;
            if ((++step % 5) == 0 && pos > 100) {
                pos -= 100;
                if (wasi_fd_seek(
                        nullptr, static_cast<uint32_t>(fd), static_cast<int64_t>(pos),
                        WASI_WHENCE_SET, &off
                    ) != WASI_ESUCCESS)
                    g_conc_bad[id] |= 4;
            }
        }
        if (wasi_fd_close(nullptr, static_cast<uint32_t>(fd)) != WASI_ESUCCESS)
            g_conc_bad[id] |= 8;
    }
    free(buf);
    return nullptr;
}

void* conc_shared_fd(void* arg)
{
    int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    uint8_t buf[512];
    for (int i = 0; i < 1200 && !g_conc_bad[id]; i++) {
        uint32_t got = conc_read(g_shared_fd, buf, sizeof(buf));
        if (!got) {
            uint64_t off = 0;
            wasi_fd_seek(
                nullptr, static_cast<uint32_t>(g_shared_fd), 0, WASI_WHENCE_SET, &off
            );
            continue;
        }
        for (uint32_t k = 1; k < got; k++)
            if (static_cast<uint8_t>(buf[k] - buf[k - 1]) != 1) {
                g_conc_bad[id] |= 16;
                break;
            }
    }
    return nullptr;
}

int run_pool(void* (*fn)(void*))
{
    pthread_t th[kConcThreads];
    memset(g_conc_bad, 0, sizeof(g_conc_bad));
    for (int i = 0; i < kConcThreads; i++)
        pthread_create(
            &th[i], nullptr, fn, reinterpret_cast<void*>(static_cast<intptr_t>(i))
        );
    int bad = 0;
    for (int i = 0; i < kConcThreads; i++) {
        pthread_join(th[i], nullptr);
        bad |= g_conc_bad[i];
    }
    return bad;
}

} // namespace

static void* test_app_ptr(uint32_t off, uint32_t size)
{
    UNUSED(off, size);
    return g_conc_dst;
}

int main()
{
    uint8_t buf[70000];
    uint64_t off = 0;

    WasiInit();
    g_size = 3 * 65536 + 1000;
    snprintf(
        g_path, sizeof(g_path), "/tmp/fauxmod_wasi_read_%d", static_cast<int>(getpid())
    );
    g_content = static_cast<uint8_t*>(malloc(g_size));
    for (size_t i = 0; i < g_size; i++)
        g_content[i] = static_cast<uint8_t>((i * 131u) ^ (i >> 7) ^ 0x5a);
    int wfd = open(g_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (wfd < 0 || write(wfd, g_content, g_size) != static_cast<ssize_t>(g_size)) exit(2);
    close(wfd);

    int fd       = open_wasi_fd(false);
    auto ufd     = static_cast<uint32_t>(fd);
    auto seek_ok = [&](int64_t delta, uint8_t whence, uint64_t want, const char* label) {
        check(
            wasi_fd_seek(nullptr, ufd, delta, whence, &off) == WASI_ESUCCESS &&
                off == want,
            label, static_cast<long long>(off)
        );
    };
    auto read_eq = [&](size_t at, uint32_t n, const char* label) {
        ssize_t got = WasiReadBuffered(&g_fds[fd], buf, n);
        check(
            got == static_cast<ssize_t>(n) && memcmp(buf, g_content + at, n) == 0, label,
            got
        );
    };

    /* 1. Sequential reads collapse into ~1 host read per window */
    memset(&g_stats, 0, sizeof(g_stats));
    size_t total     = 0;
    uint64_t logical = 0;
    while (total < g_size) {
        uint32_t want =
            static_cast<uint32_t>(g_size - total < 4096 ? g_size - total : 4096);
        ssize_t got = WasiReadBuffered(&g_fds[fd], buf, want);
        logical++;
        if (got != static_cast<ssize_t>(want) ||
            memcmp(buf, g_content + total, want) != 0) {
            check(false, "sequential read chunk", got);
            break;
        }
        total += static_cast<size_t>(got);
    }
    check(total == g_size, "sequential read reached EOF", static_cast<long long>(total));
    check(
        g_stats.host_reads < logical, "host reads < logical reads",
        static_cast<long long>(g_stats.host_reads)
    );
    check(
        g_stats.host_reads <= static_cast<uint64_t>(g_size / WASI_READAHEAD + 2),
        "host reads bounded by window count",
        static_cast<long long>(g_stats.host_reads)
    );
    check(
        g_stats.buffered_bytes == g_size, "all bytes served from windows",
        static_cast<long long>(g_stats.buffered_bytes)
    );
    check(
        wasi_fd_tell(nullptr, ufd, &off) == WASI_ESUCCESS && off == g_size,
        "tell == file size", static_cast<long long>(off)
    );

    /* 2. Seeks inside live window cost 0 host reads */
    seek_ok(0, WASI_WHENCE_SET, 0, "seek SET 0");
    read_eq(0, 100, "read 100 @ 0");
    uint64_t hb = g_stats.host_reads;
    seek_ok(-50, WASI_WHENCE_CUR, 50, "seek CUR -50 (back into window)");
    read_eq(50, 100, "read 100 @ 50");
    check(
        g_stats.host_reads == hb, "backseek in window: 0 host reads",
        static_cast<long long>(g_stats.host_reads - hb)
    );
    seek_ok(1000, WASI_WHENCE_CUR, 1150, "seek CUR +1000 (forward in window)");
    read_eq(1150, 100, "read 100 @ 1150");
    check(
        g_stats.host_reads == hb, "forward seek in window: 0 host reads",
        static_cast<long long>(g_stats.host_reads - hb)
    );

    /* 3. Direct >= window read bypasses buffer; later small read refills */
    seek_ok(0, WASI_WHENCE_SET, 0, "seek 0 before bypass");
    void* wptr  = g_fds[fd].rbuf;
    int wvalid  = g_fds[fd].rbuf_valid;
    hb          = g_stats.host_reads;
    ssize_t got = WasiHostReadAt(&g_fds[fd], buf, 65536);
    check(got == 65536 && memcmp(buf, g_content, 65536) == 0, "direct 64 KiB read", got);
    check(
        g_stats.host_reads == hb + 1, "direct read = one host read",
        static_cast<long long>(g_stats.host_reads - hb)
    );
    check(
        g_fds[fd].rbuf == wptr && g_fds[fd].rbuf_valid == wvalid,
        "direct read bypassed window"
    );
    seek_ok(65536, WASI_WHENCE_SET, 65536, "seek after bypass");
    hb = g_stats.host_reads;
    read_eq(65536, 4096, "reread after bypass");
    check(
        g_stats.host_reads == hb + 1, "reread fills one window",
        static_cast<long long>(g_stats.host_reads - hb)
    );

    /* 4. EOF & invalid/overflowing seeks */
    seek_ok(static_cast<int64_t>(g_size), WASI_WHENCE_SET, g_size, "seek to EOF");
    hb = g_stats.host_reads;
    check(WasiReadBuffered(&g_fds[fd], buf, 100) == 0, "read at EOF = 0");
    check(
        WasiReadBuffered(&g_fds[fd], buf, 100) == 0 && g_stats.host_reads == hb + 1,
        "repeat EOF uses cached EOF", static_cast<long long>(g_stats.host_reads - hb)
    );
    check(
        wasi_fd_seek(nullptr, ufd, -1, WASI_WHENCE_SET, &off) == WASI_EINVAL,
        "SEEK_SET -1 rejected"
    );
    check(
        wasi_fd_seek(nullptr, ufd, INT64_MAX, WASI_WHENCE_SET, &off) == WASI_ESUCCESS,
        "SEEK_SET INT64_MAX"
    );
    check(
        wasi_fd_seek(nullptr, ufd, 1, WASI_WHENCE_CUR, &off) == WASI_EINVAL,
        "SEEK_CUR overflow rejected"
    );

    /* 5. Close & reset */
    check(wasi_fd_close(nullptr, ufd) == WASI_ESUCCESS, "fd_close");
    check(!g_fds[fd].used && !g_fds[fd].rbuf, "close freed window");
    check(wasi_fd_close(nullptr, ufd) == WASI_EBADF, "double close -> EBADF");
    fd = open_wasi_fd(false);
    (void)WasiReadBuffered(&g_fds[fd], buf, 4096);
    faux::WasiReset();
    int leak = 0;
    for (int i = 0; i < WASI_MAX_FDS; i++)
        if (g_fds[i].used || g_fds[i].rbuf) leak |= 1;
    check(leak == 0, "WasiReset released descriptors and windows", leak);

    /* 6. 8-thread concurrency (per-thread fds & shared fd) */
    for (size_t k = 0; k < g_size; k++) g_content[k] = static_cast<uint8_t>(k);
    wfd = open(g_path, O_WRONLY | O_TRUNC);
    if (wfd < 0 || write(wfd, g_content, g_size) != static_cast<ssize_t>(g_size)) exit(2);
    close(wfd);
    WasiInit();
    check(run_pool(conc_own_fd) == 0, "8 threads x 20 open/read/seek/close");
    g_shared_fd = open_wasi_fd(true);
    check(run_pool(conc_shared_fd) == 0, "8 threads sharing one fd: no torn reads");
    wasi_fd_close(nullptr, static_cast<uint32_t>(g_shared_fd));

    /* 7. Non-NUL-terminated WASI path slice */
    char slice[128], resolved[256] {};
    size_t plen = strlen(g_path);
    memset(slice, 'X', sizeof(slice));
    memcpy(slice, g_path, plen);
    int rc = WasiResolvePath(
        3, slice, static_cast<uint32_t>(plen), resolved, sizeof(resolved)
    );
    check(
        rc == WASI_ESUCCESS && strcmp(resolved, g_path) == 0,
        "non-NUL-terminated WASI path slice bounded by path_len", rc
    );

    unlink(g_path);
    free(g_content);
    printf(
        "%s: %d checks, %d failures\n", g_failures ? "FAIL" : "PASS", g_checks, g_failures
    );
    return g_failures ? 1 : 0;
}
