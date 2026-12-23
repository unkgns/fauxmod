/* wire_host.hpp - strongly-typed Host callers generated from fauxmod_wire_ops.def.
 * SPDX-License-Identifier: MIT
 */
#ifndef FAUXMOD_CORE_WIRE_HOST_HPP
#define FAUXMOD_CORE_WIRE_HOST_HPP

#include <fmod_common.h>

#include "boundary.hpp"
#include "fauxmod_wire_sig.hpp"

namespace faux {

enum class WireOpId : uint16_t {
#define FAUX_WIRE_OP(name, sig) name,
#include "fauxmod_wire_ops.def"
#undef FAUX_WIRE_OP
    kCount,
};

inline constexpr uint16_t kWireOpCount = static_cast<uint16_t>(WireOpId::kCount);
inline constexpr uint8_t kWireMaxArgs  = 8;

namespace wire {

// clang-format off
template <typename T>   struct HostArg                      { using type = T; };
template <typename Tag> struct HostArg<sig::Handle<Tag>>    { using type = GuestHandle<Tag>; };
template <typename Tag> struct HostArg<sig::HandlePtr<Tag>> { using type = GuestPtr<GuestHandle<Tag>>; };
template <typename T>   struct HostArg<sig::Ptr<T>>         { using type = GuestPtr<T>; };
template <typename T>   struct HostArg<sig::CPtr<T>>        { using type = GuestPtr<const T>; };
template <typename T> using HostArg_t = typename HostArg<T>::type;

template <typename T> struct WasmArgKind { static constexpr wasm_valkind_t value = WASM_I32; };
template <> struct WasmArgKind<int64_t>  { static constexpr wasm_valkind_t value = WASM_I64; };
template <> struct WasmArgKind<uint64_t> { static constexpr wasm_valkind_t value = WASM_I64; };
template <> struct WasmArgKind<float>    { static constexpr wasm_valkind_t value = WASM_F32; };
template <> struct WasmArgKind<double>   { static constexpr wasm_valkind_t value = WASM_F64; };
// clang-format on

struct WireOpMeta {
    const char* sym;
    uint8_t nparams;
    uint8_t nresults;
    wasm_valkind_t param_types[kWireMaxArgs];
};

template <typename WireSig>
struct MakeWireMeta;

template <typename RetKind, typename... WArgs>
struct MakeWireMeta<RetKind(WArgs...)> {
    static_assert(sizeof...(WArgs) <= kWireMaxArgs, "increase kWireMaxArgs");

    static constexpr WireOpMeta make(const char* sym)
    {
        return {
            sym,
            static_cast<uint8_t>(sizeof...(WArgs)),
            static_cast<uint8_t>(std::is_same_v<RetKind, sig::WireVoid> ? 0 : 1),
            { WasmArgKind<WArgs>::value... },
        };
    }
};

using namespace sig;

inline constexpr WireOpMeta kWireOpMeta[kWireOpCount] = {
#define FAUX_WIRE_OP(name, sig) MakeWireMeta<sig>::make("faux_wire_" #name),
#include "fauxmod_wire_ops.def"
#undef FAUX_WIRE_OP
};

inline constexpr const char* OpName(WireOpId op)
{
    return kWireOpMeta[static_cast<uint16_t>(op)].sym;
}

template <typename WireSig>
struct HostOp;

template <typename RetKind, typename... WArgs>
struct HostOp<RetKind(WArgs...)> {
    WireOpId op;

    auto operator()(HostArg_t<WArgs>... args) const
    {
        if constexpr (std::is_same_v<RetKind, sig::WireVoid>) {
            int32_t dummy = 0;
            CallWireRaw(op, &dummy, args...);
        } else if constexpr (std::is_same_v<RetKind, sig::WireBool>) {
            return CallWire(op, int32_t { 0 }, args...);
        } else {
            return CallWire(op, static_cast<int32_t>(FMOD_ERR_INTERNAL), args...);
        }
    }

    int raw(int32_t* out_ret, HostArg_t<WArgs>... args) const
    {
        return CallWireRaw(op, out_ret, args...);
    }
};

#define FAUX_WIRE_OP(name, sig) inline constexpr HostOp<sig> name { WireOpId::name };
#include "fauxmod_wire_ops.def"
#undef FAUX_WIRE_OP

} // namespace wire
} // namespace faux

#endif /* FAUXMOD_CORE_WIRE_HOST_HPP */
