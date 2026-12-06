/* boundary.hpp - compile-time type-safe LP64 <-> wasm32 boundary primitives.
 * SPDX-License-Identifier: MIT
 */
#ifndef FAUXMOD_CORE_BOUNDARY_HPP
#define FAUXMOD_CORE_BOUNDARY_HPP

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

#include "fauxmod.h"
#include "fauxmod_wire.h"
#include "platform.hpp"
#include "wasm_export.h"

namespace faux {

/* Explicitly allow only pointer-free scalars and verified wire/POD structs */
template <typename T>
struct IsAllowedWireStruct : std::false_type {};

template <> struct IsAllowedWireStruct<faux_wire_abi_info> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_guid> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_vec3> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_3d_attributes> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_param_id> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_param_desc> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_cpu_usage> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_buffer_info> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_buffer_usage> : std::true_type {};
template <> struct IsAllowedWireStruct<faux_wire_driver_info> : std::true_type {};

template <typename Tag>
class GuestHandle;

template <typename T>
struct IsGuestHandle : std::false_type {};

template <typename Tag>
struct IsGuestHandle<GuestHandle<Tag>> : std::true_type {};

template <typename T>
concept WireValue =
    !std::is_pointer_v<std::remove_cv_t<T>> &&
    std::is_trivially_copyable_v<T> &&
    (std::is_arithmetic_v<std::remove_cv_t<T>> ||
     IsAllowedWireStruct<std::remove_cv_t<T>>::value ||
     IsGuestHandle<std::remove_cv_t<T>>::value);

/* 32-bit offset into fixed-base Guest linear memory */
template <WireValue T>
class GuestPtr {
public:
    constexpr GuestPtr() = default;
    constexpr explicit GuestPtr(uint32_t off) : off_(off) {}

    /* Allow implicit mutable -> const GuestPtr conversion (for CPtr<T> wire ops) */
    template <typename U>
        requires std::is_same_v<T, const U>
    constexpr GuestPtr(GuestPtr<U> other) : off_(other.raw()) {}

    constexpr uint32_t raw() const { return off_; }
    constexpr bool valid() const { return off_ != 0; }
    explicit constexpr operator bool() const { return off_ != 0; }

    constexpr GuestPtr<T> at(size_t index) const {
        return GuestPtr<T>(off_ + static_cast<uint32_t>(index * sizeof(T)));
    }

    constexpr GuestPtr<T> aligned_up(uint32_t align) const
        requires (sizeof(T) == 1) {
        uint32_t mask = align - 1u;
        return GuestPtr<T>((off_ + mask) & ~mask);
    }

    template <WireValue U>
        requires (sizeof(T) == 1 && sizeof(U) == 1 &&
                  (!std::is_const_v<T> || std::is_const_v<U>))
    constexpr GuestPtr<U> as_bytes() const {
        return GuestPtr<U>(off_);
    }

private:
    uint32_t off_{0};
};

/* Strongly-typed opaque FMOD object handle inside Guest linear memory */
template <typename Tag>
class GuestHandle {
public:
    constexpr GuestHandle() = default;
    constexpr explicit GuestHandle(uint32_t off) : off_(off) {}

    constexpr uint32_t raw() const { return off_; }
    constexpr bool is_null() const { return off_ == 0; }
    explicit constexpr operator bool() const { return off_ != 0; }
    constexpr bool operator==(const GuestHandle &other) const = default;

    Tag *to_host() const {
        return reinterpret_cast<Tag *>(static_cast<uintptr_t>(off_));
    }

    [[nodiscard]] static bool from_host(const Tag *h, GuestHandle<Tag> &out) {
        uintptr_t v = reinterpret_cast<uintptr_t>(h);
        if (v == 0) {
            out = GuestHandle<Tag>(0);
            return true;
        }
        /* Real guest heap addresses are strictly below 0x80000000u (128 MiB max);
         * high bit 31 is reserved for synthetic host-only handles. */
        if (v > 0x7fffffffu) return false;
        out = GuestHandle<Tag>(static_cast<uint32_t>(v));
        return true;
    }

private:
    uint32_t off_{0};
};
static_assert(sizeof(GuestHandle<int>) == 4, "GuestHandle must match wasm32 pointer width");
static_assert(std::is_trivially_copyable_v<GuestHandle<int>>, "GuestHandle must be trivially copyable");

/* Unpack a required (non-null, guest-range) host handle with type deduction */
template <typename Tag>
[[nodiscard]] inline GuestHandle<Tag> RequireHandle(const Tag *h) {
    GuestHandle<Tag> out;
    return (GuestHandle<Tag>::from_host(h, out) && out) ? out : GuestHandle<Tag>{};
}

/* Core memory copy & call primitives implemented in runtime.cpp */
bool GuestWriteBytes(uint32_t dst_off, const void *src, uint32_t bytes);
bool GuestReadBytes(void *dst, uint32_t src_off, uint32_t bytes);
bool GuestZeroBytes(uint32_t dst_off, uint32_t bytes);
bool GuestReadCStr(uint32_t src_off, char *dst, size_t cap);
const char *InternGuestString(uint32_t src_off);

GuestPtr<uint8_t> ScratchBumpAlloc(uint32_t bytes, bool &from_heap);
void ScratchHeapFree(GuestPtr<uint8_t> ptr);
uint32_t ScratchGetCursor();
void ScratchSetCursor(uint32_t cursor);

GuestPtr<uint8_t> GuestHeapAlloc(uint32_t bytes);
void GuestHeapFree(GuestPtr<uint8_t> ptr);

enum class WireOpId : uint16_t;

int CallGuestRaw(WireOpId op, wasm_val_t *args, uint32_t nargs, int32_t *ret);
int EnsureAutoStarted();
void AcquireApiLock();
bool TryAcquireApiLock();
void ReleaseApiLock();
bool IsApiLockHeld();

template <WireValue T>
    requires (!std::is_const_v<T>)
[[nodiscard]] inline bool CopyIn(GuestPtr<T> dst, const T *src, size_t count = 1) {
    if (!dst || !src || count == 0) return false;
    return GuestWriteBytes(dst.raw(), src,
                           static_cast<uint32_t>(count * sizeof(T)));
}

template <WireValue T>
[[nodiscard]] inline bool CopyOut(std::remove_cv_t<T> *dst, GuestPtr<T> src,
                                  size_t count = 1) {
    if (!dst || !src || count == 0) return false;
    return GuestReadBytes(dst, src.raw(),
                          static_cast<uint32_t>(count * sizeof(T)));
}

template <WireValue T>
inline std::remove_cv_t<T> ReadVal(GuestPtr<T> src) {
    std::remove_cv_t<T> v{};
    if (src) GuestReadBytes(&v, src.raw(), sizeof(T));
    return v;
}

inline bool ReadCStr(GuestPtr<const char> src, char *dst, size_t cap) {
    return GuestReadCStr(src.raw(), dst, cap);
}

/* RAII Scope Guard: holds API lock + unwinds bump scratch + frees fallback heap */
class ApiScope {
public:
    ApiScope() {
        AcquireApiLock();
        saved_cursor_ = ScratchGetCursor();
    }
    ~ApiScope() {
        for (uint32_t i = 0; i < heap_count_; i++) {
            ScratchHeapFree(heap_bufs_[i]);
        }
        ScratchSetCursor(saved_cursor_);
        ReleaseApiLock();
    }

    ApiScope(const ApiScope &) = delete;
    ApiScope &operator=(const ApiScope &) = delete;

    template <WireValue T>
    [[nodiscard]] GuestPtr<T> alloc(size_t count = 1, bool zero = true) {
        if (count == 0) count = 1;
        uint32_t bytes = static_cast<uint32_t>(count * sizeof(T));
        bool from_heap = false;
        GuestPtr<uint8_t> buf = ScratchBumpAlloc(bytes, from_heap);
        if (!buf) return GuestPtr<T>(0);
        if (from_heap) {
            if (heap_count_ < kMaxHeapFallbacks) {
                heap_bufs_[heap_count_++] = buf;
            } else {
                ScratchHeapFree(buf);
                return GuestPtr<T>(0);
            }
        } else if (zero) {
            GuestZeroBytes(buf.raw(), bytes);
        }
        return GuestPtr<T>(buf.raw());
    }

    template <WireValue T>
    [[nodiscard]] GuestPtr<T> in_pod(const T &v) {
        GuestPtr<T> p = alloc<T>(1, false);
        if (p && !CopyIn(p, &v, 1)) return GuestPtr<T>(0);
        return p;
    }

    [[nodiscard]] GuestPtr<char> dup_str(const char *s) {
        if (!s) return GuestPtr<char>(0);
        size_t len = strlen(s) + 1;
        GuestPtr<char> p = alloc<char>(len, false);
        if (p && !CopyIn(p, s, len)) return GuestPtr<char>(0);
        return p;
    }

private:
    static constexpr uint32_t kMaxHeapFallbacks = 8;
    uint32_t          saved_cursor_{0};
    uint32_t          heap_count_{0};
    GuestPtr<uint8_t> heap_bufs_[kMaxHeapFallbacks]{};
};

/* Compile-time conversion of C++ typed arguments to wasm_val_t */
inline wasm_val_t ToWasmVal(int32_t v)  { return { WASM_I32, {}, { .i32 = v } }; }
inline wasm_val_t ToWasmVal(uint32_t v) { return ToWasmVal(static_cast<int32_t>(v)); }
inline wasm_val_t ToWasmVal(int64_t v)  { return { WASM_I64, {}, { .i64 = v } }; }
inline wasm_val_t ToWasmVal(float v)    { return { WASM_F32, {}, { .f32 = v } }; }
inline wasm_val_t ToWasmVal(double v)   { return { WASM_F64, {}, { .f64 = v } }; }

template <WireValue T>
inline wasm_val_t ToWasmVal(GuestPtr<T> p) {
    return ToWasmVal(p.raw());
}

template <typename Tag>
inline wasm_val_t ToWasmVal(GuestHandle<Tag> h) {
    return ToWasmVal(h.raw());
}

template <typename... Args>
inline int CallWireRaw(WireOpId op, int32_t *out_ret, Args... args) {
    if constexpr (sizeof...(Args) == 0) {
        return CallGuestRaw(op, nullptr, 0, out_ret);
    } else {
        wasm_val_t vals[sizeof...(Args)] = { ToWasmVal(args)... };
        return CallGuestRaw(op, vals, static_cast<uint32_t>(sizeof...(Args)),
                            out_ret);
    }
}

template <typename... Args>
inline int32_t CallWire(WireOpId op, int32_t fallback_err, Args... args) {
    int32_t r = fallback_err;
    if (CallWireRaw(op, &r, args...) != 0) return fallback_err;
    return r;
}

} // namespace faux

#endif /* FAUXMOD_CORE_BOUNDARY_HPP */
