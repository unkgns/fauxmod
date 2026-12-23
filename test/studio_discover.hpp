/* studio_discover.hpp - Shared zero-STL-heap helpers for FMOD Studio tests &
 * benchmarks (bank/event discovery, POD dynamic arrays, monotonic/CPU timers).
 *
 * Designed for -std=c++20 -fno-exceptions -fno-rtti linked via the C driver
 * (no libstdc++/libc++): uses calloc/realloc/free + qsort only.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <fmod_studio.h>

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string_view>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

namespace ftest {

template <class T>
struct PodVec {
    T* data = nullptr;
    int len = 0;
    int cap = 0;

    PodVec()                         = default;
    PodVec(const PodVec&)            = delete;
    PodVec& operator=(const PodVec&) = delete;
    ~PodVec() { free(data); }

    T* push_slot()
    {
        if (len == cap) {
            int ncap = cap ? cap * 2 : 16;
            auto* nd =
                static_cast<T*>(realloc(data, static_cast<size_t>(ncap) * sizeof(T)));
            if (!nd) return nullptr;
            data = nd;
            cap  = ncap;
        }
        memset(&data[len], 0, sizeof(T));
        return &data[len++];
    }

    void sort(int (*cmp)(const void*, const void*))
    {
        if (len > 1) qsort(data, static_cast<size_t>(len), sizeof(T), cmp);
    }

    T& operator[](int i) { return data[i]; }
    const T& operator[](int i) const { return data[i]; }
};

inline double clock_ms(clockid_t clk)
{
    struct timespec ts {};
    clock_gettime(clk, &ts);
    return static_cast<double>(ts.tv_sec) * 1000.0 +
           static_cast<double>(ts.tv_nsec) / 1e6;
}
inline double now_ms() { return clock_ms(CLOCK_MONOTONIC); }
inline double cpu_ms() { return clock_ms(CLOCK_PROCESS_CPUTIME_ID); }

struct Timing {
    double wall_ms = 0.0, cpu_ms = 0.0;
    void start()
    {
        wall_ms = now_ms();
        cpu_ms  = ::ftest::cpu_ms();
    }
    void stop()
    {
        wall_ms = now_ms() - wall_ms;
        cpu_ms  = ::ftest::cpu_ms() - cpu_ms;
    }
};

struct BankFile {
    char name[256];
    int tier; /* 0 = Master*, 1 = *.strings.bank, 2 = secondary */
    uint64_t size;
};

inline bool discover_banks(
    const char* dir, PodVec<BankFile>& out, bool sort_sec_by_size, int max_count = 0
)
{
    DIR* dp = opendir(dir);
    if (!dp) return false;
    while (struct dirent* de = readdir(dp)) {
        if (max_count > 0 && out.len >= max_count) break;
        std::string_view sv(de->d_name);
        if (sv.size() <= 5 || !sv.ends_with(".bank") ||
            sv.size() >= sizeof(BankFile::name))
            continue;
        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        struct stat st {};
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        BankFile* bf = out.push_slot();
        if (!bf) {
            closedir(dp);
            return false;
        }
        memcpy(bf->name, de->d_name, sv.size() + 1);
        bool is_str = sv.ends_with(".strings.bank");
        bool is_mst =
            !is_str && sv.size() >= 6 && strncasecmp(de->d_name, "master", 6) == 0;
        bf->tier = is_mst ? 0 : (is_str ? 1 : 2);
        bf->size = static_cast<uint64_t>(st.st_size);
    }
    closedir(dp);
    if (out.len == 0) return false;
    out.sort(sort_sec_by_size
        ? [](const void *pa, const void *pb) -> int {
            const auto *a = static_cast<const BankFile *>(pa);
            const auto *b = static_cast<const BankFile *>(pb);
            if (a->tier != b->tier) return a->tier - b->tier;
            if (a->tier == 2 && a->size != b->size) return a->size < b->size ? -1 : 1;
            return strcmp(a->name, b->name);
        }
        : [](const void *pa, const void *pb) -> int {
            const auto *a = static_cast<const BankFile *>(pa);
            const auto *b = static_cast<const BankFile *>(pb);
            return a->tier != b->tier ? (a->tier - b->tier) : strcmp(a->name, b->name);
        });
    return true;
}

struct EventInfo {
    char path[512];
    FMOD_STUDIO_EVENTDESCRIPTION* desc;
    FMOD_STUDIO_BANK* bank;
    int length_ms;
    bool is_oneshot;
};

inline void collect_events(
    FMOD_STUDIO_BANK* const* banks, int nbanks, PodVec<EventInfo>& out, bool sort_by_path
)
{
    for (int b = 0; b < nbanks; b++) {
        int ec = 0;
        if (!banks[b] || FMOD_Studio_Bank_GetEventCount(banks[b], &ec) != FMOD_OK ||
            ec <= 0)
            continue;
        auto* descs = static_cast<FMOD_STUDIO_EVENTDESCRIPTION**>(
            calloc(static_cast<size_t>(ec), sizeof(FMOD_STUDIO_EVENTDESCRIPTION*))
        );
        if (!descs) continue;
        int listed = 0;
        if (FMOD_Studio_Bank_GetEventList(banks[b], descs, ec, &listed) == FMOD_OK) {
            for (int i = 0; i < listed; i++) {
                FMOD_BOOL snap = 0;
                if (FMOD_Studio_EventDescription_IsSnapshot(descs[i], &snap) == FMOD_OK &&
                    snap)
                    continue;
                char path[512] {};
                int ret = 0;
                if (FMOD_Studio_EventDescription_GetPath(
                        descs[i], path, sizeof(path), &ret
                    ) != FMOD_OK ||
                    strncmp(path, "event:/", 7) != 0)
                    continue;
                EventInfo* ei = out.push_slot();
                if (!ei) break;
                snprintf(ei->path, sizeof(ei->path), "%s", path);
                ei->desc = descs[i];
                ei->bank = banks[b];
                FMOD_Studio_EventDescription_GetLength(descs[i], &ei->length_ms);
                FMOD_BOOL oneshot = 1;
                FMOD_Studio_EventDescription_IsOneshot(descs[i], &oneshot);
                ei->is_oneshot = oneshot != 0;
            }
        }
        free(descs);
    }
    if (sort_by_path) {
        out.sort([](const void* pa, const void* pb) -> int {
            return strcmp(
                static_cast<const EventInfo*>(pa)->path,
                static_cast<const EventInfo*>(pb)->path
            );
        });
    }
}

} // namespace ftest
