/* cpp_forward.hpp - compile-time type-directed C++ -> C ABI forwarding helpers.
 *
 * Extracts exact member-function signatures directly from the vendor FMOD C++
 * headers (<fmod.hpp> / <fmod_studio.hpp>) via decltype(&Class::method),
 * checks handle casts against an explicit CppToC<CppClass> whitelist, adapts
 * bool / bool* <-> FMOD_BOOL / FMOD_BOOL* and return types, and forwards to
 * the corresponding C ABI function.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FAUXMOD_ABI_CPP_FORWARD_HPP
#define FAUXMOD_ABI_CPP_FORWARD_HPP

#include <stddef.h>
#include <tuple>
#include <type_traits>
#include <utility>

#include <fmod.hpp>

namespace faux::abi {

/* ------------------------------------------------------------------ */
/* Explicit C++ opaque class <-> C opaque struct mapping              */
/* ------------------------------------------------------------------ */

template <typename CppClass>
struct CppToC {
    using type = void;
};

// clang-format off
template <> struct CppToC<FMOD::System>       { using type = FMOD_SYSTEM; };
template <> struct CppToC<FMOD::Sound>        { using type = FMOD_SOUND; };
template <> struct CppToC<FMOD::Channel>      { using type = FMOD_CHANNEL; };
template <> struct CppToC<FMOD::ChannelGroup> { using type = FMOD_CHANNELGROUP; };
template <> struct CppToC<FMOD::SoundGroup>   { using type = FMOD_SOUNDGROUP; };

#ifdef FMOD_STUDIO_HPP
template <> struct CppToC<FMOD::Studio::System>           { using type = FMOD_STUDIO_SYSTEM; };
template <> struct CppToC<FMOD::Studio::EventDescription> { using type = FMOD_STUDIO_EVENTDESCRIPTION; };
template <> struct CppToC<FMOD::Studio::EventInstance>    { using type = FMOD_STUDIO_EVENTINSTANCE; };
template <> struct CppToC<FMOD::Studio::Bus>              { using type = FMOD_STUDIO_BUS; };
template <> struct CppToC<FMOD::Studio::VCA>              { using type = FMOD_STUDIO_VCA; };
template <> struct CppToC<FMOD::Studio::Bank>             { using type = FMOD_STUDIO_BANK; };
template <> struct CppToC<FMOD::Studio::CommandReplay>    { using type = FMOD_STUDIO_COMMANDREPLAY; };
#if FMOD_VERSION < 0x00020000
template <> struct CppToC<FMOD::Studio::ParameterInstance> { using type = FMOD_STUDIO_PARAMETERINSTANCE; };
#endif
#endif
// clang-format on

template <typename CppClass, typename CStruct>
inline constexpr bool kIsHandlePair =
    !std::is_void_v<typename CppToC<CppClass>::type> &&
    std::is_same_v<typename CppToC<CppClass>::type, CStruct>;

/* ------------------------------------------------------------------ */
/* Member / static function signature traits from vendor headers      */
/* ------------------------------------------------------------------ */

template <typename FnPtr>
struct MemFnTrait;

template <typename R, typename C, typename... Args>
struct MemFnTrait<R (C::*)(Args...)> {
    using Ret                      = R;
    using Class                    = C;
    static constexpr bool kConst   = false;
    static constexpr bool kStatic  = false;
    static constexpr size_t kArity = sizeof...(Args);
    using ArgsTuple                = std::tuple<Args...>;
    template <size_t I>
    using Arg = std::tuple_element_t<I, ArgsTuple>;
};

template <typename R, typename C, typename... Args>
struct MemFnTrait<R (C::*)(Args...) const> {
    using Ret                      = R;
    using Class                    = C;
    static constexpr bool kConst   = true;
    static constexpr bool kStatic  = false;
    static constexpr size_t kArity = sizeof...(Args);
    using ArgsTuple                = std::tuple<Args...>;
    template <size_t I>
    using Arg = std::tuple_element_t<I, ArgsTuple>;
};

template <typename R, typename... Args>
struct MemFnTrait<R (*)(Args...)> {
    using Ret                      = R;
    using Class                    = void;
    static constexpr bool kConst   = false;
    static constexpr bool kStatic  = true;
    static constexpr size_t kArity = sizeof...(Args);
    using ArgsTuple                = std::tuple<Args...>;
    template <size_t I>
    using Arg = std::tuple_element_t<I, ArgsTuple>;
};

/* ------------------------------------------------------------------ */
/* Type-directed argument & return adapters (C++ ABI -> C ABI)        */
/* ------------------------------------------------------------------ */

template <typename CppArg, typename CParam, typename Enable = void>
struct CppArgAdapter;

/* 1. Exact match */
template <typename T>
struct CppArgAdapter<T, T> {
    T val;
    explicit CppArgAdapter(T v) : val(v) {}
    T get() const { return val; }
    void commit(bool) const {}
};

/* 2. bool -> FMOD_BOOL */
template <>
struct CppArgAdapter<bool, FMOD_BOOL> {
    FMOD_BOOL val;
    explicit CppArgAdapter(bool v) : val(v ? 1 : 0) {}
    FMOD_BOOL get() const { return val; }
    void commit(bool) const {}
};

/* 3. bool* -> FMOD_BOOL* (commit on FMOD_OK) */
template <>
struct CppArgAdapter<bool*, FMOD_BOOL*> {
    bool* dst;
    FMOD_BOOL tmp { 0 };
    explicit CppArgAdapter(bool* p) : dst(p) {}
    FMOD_BOOL* get() { return &tmp; }
    void commit(bool ok) const
    {
        if (ok && dst) *dst = (tmp != 0);
    }
};

/* 4. CppClass* / const CppClass* -> CStruct* (whitelisted handle pair) */
template <typename CppPtr, typename CStruct>
struct CppArgAdapter<
    CppPtr*,
    CStruct*,
    std::enable_if_t<kIsHandlePair<std::remove_const_t<CppPtr>, CStruct>>> {
    CStruct* ptr;
    explicit CppArgAdapter(CppPtr* p)
        : ptr(reinterpret_cast<CStruct*>(const_cast<std::remove_const_t<CppPtr>*>(p)))
    {}
    CStruct* get() const { return ptr; }
    void commit(bool) const {}
};

/* 5. CppClass** -> CStruct** (whitelisted out-handle / list pair) */
template <typename CppClass, typename CStruct>
struct CppArgAdapter<
    CppClass**,
    CStruct**,
    std::enable_if_t<kIsHandlePair<CppClass, CStruct>>> {
    CStruct** ptr;
    explicit CppArgAdapter(CppClass** p) : ptr(reinterpret_cast<CStruct**>(p)) {}
    CStruct** get() const { return ptr; }
    void commit(bool) const {}
};

/* 6. const FMOD_3D_ATTRIBUTES* -> FMOD_3D_ATTRIBUTES* (1.10 C API lacks const) */
template <>
struct CppArgAdapter<const FMOD_3D_ATTRIBUTES*, FMOD_3D_ATTRIBUTES*> {
    FMOD_3D_ATTRIBUTES* ptr;
    explicit CppArgAdapter(const FMOD_3D_ATTRIBUTES* p)
        : ptr(const_cast<FMOD_3D_ATTRIBUTES*>(p))
    {}
    FMOD_3D_ATTRIBUTES* get() const { return ptr; }
    void commit(bool) const {}
};

template <
    typename CppRet,
    auto CFn,
    typename CRet,
    typename... CParams,
    typename... CppArgs>
inline CppRet ForwardCallImpl(CRet (*)(CParams...), CppArgs... args)
{
    static_assert(
        sizeof...(CParams) == sizeof...(CppArgs), "C++ method / C API arity mismatch"
    );
    std::tuple<CppArgAdapter<CppArgs, CParams>...> adapted {
        CppArgAdapter<CppArgs, CParams> { args }...
    };
    CRet r = std::apply([](auto&... a) { return CFn(a.get()...); }, adapted);
    if constexpr (std::is_same_v<CRet, FMOD_RESULT>) {
        bool ok = (r == FMOD_OK);
        std::apply([ok](auto&... a) { (a.commit(ok), ...); }, adapted);
        return r;
    } else if constexpr (std::is_same_v<CppRet, bool> &&
                         std::is_same_v<CRet, FMOD_BOOL>) {
        return r != 0;
    } else {
        return r;
    }
}

template <typename CppRet, auto CFn, typename... CppArgs>
inline CppRet ForwardCall(CppArgs... args)
{
    return ForwardCallImpl<CppRet, CFn>(CFn, args...);
}

/* In FMOD Core (1.10-2.04), FMOD_ChannelGroup_* and FMOD_Channel_* for shared
 * ChannelControl operations are thin C wrappers around the same polymorphic
 * FMOD::ChannelControl::* methods, which validate both Channel and ChannelGroup
 * handles internally; forwarding through GroupFn handles both types in a single
 * guest call. */
template <auto GroupFn, typename... CppArgs>
inline FMOD_RESULT ForwardChannelControl(FMOD::ChannelControl* self, CppArgs... args)
{
    return ForwardCall<FMOD_RESULT, GroupFn>(
        static_cast<FMOD::ChannelGroup*>(self), args...
    );
}

} // namespace faux::abi

/* ------------------------------------------------------------------ */
/* Out-of-line C++ method definition binders                          */
/* ------------------------------------------------------------------ */

#define FAUX_CPP_TRAIT(Cls, meth) ::faux::abi::MemFnTrait<decltype(&Cls::meth)>

// clang-format off
#define FAUX_CPP_FWD_CC_0(meth, grp_fn)                                             \
    static_assert(!FAUX_CPP_TRAIT(ChannelControl, meth)::kConst &&                  \
                      FAUX_CPP_TRAIT(ChannelControl, meth)::kArity == 0,            \
                  "ChannelControl::" #meth " signature");                           \
    FAUX_CPP_TRAIT(ChannelControl, meth)::Ret F_API ChannelControl::meth() {        \
        return ::faux::abi::ForwardChannelControl<grp_fn>(this);                    \
    }
#define FAUX_CPP_FWD_CC_1(meth, grp_fn)                                             \
    static_assert(!FAUX_CPP_TRAIT(ChannelControl, meth)::kConst &&                  \
                      FAUX_CPP_TRAIT(ChannelControl, meth)::kArity == 1,            \
                  "ChannelControl::" #meth " signature");                           \
    FAUX_CPP_TRAIT(ChannelControl, meth)::Ret F_API ChannelControl::meth(           \
        FAUX_CPP_TRAIT(ChannelControl, meth)::Arg<0> a0) {                          \
        return ::faux::abi::ForwardChannelControl<grp_fn>(this, a0);                \
    }

#define FAUX_CPP_FWD_0(Cls, meth, cfn, qual)                                        \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth() qual {                         \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(this); \
    }
#define FAUX_CPP_FWD_1(Cls, meth, cfn, qual)                                        \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth(                                 \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<0> a0) qual {                                \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(       \
            this, a0);                                                              \
    }
#define FAUX_CPP_FWD_2(Cls, meth, cfn, qual)                                        \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth(                                 \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<0> a0,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<1> a1) qual {                                \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(       \
            this, a0, a1);                                                          \
    }
#define FAUX_CPP_FWD_3(Cls, meth, cfn, qual)                                        \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth(                                 \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<0> a0,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<1> a1,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<2> a2) qual {                                \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(       \
            this, a0, a1, a2);                                                      \
    }
#define FAUX_CPP_FWD_4(Cls, meth, cfn, qual)                                        \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth(                                 \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<0> a0,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<1> a1,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<2> a2,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<3> a3) qual {                                \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(       \
            this, a0, a1, a2, a3);                                                  \
    }
#define FAUX_CPP_FWD_5(Cls, meth, cfn, qual)                                        \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth(                                 \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<0> a0,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<1> a1,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<2> a2,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<3> a3,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<4> a4) qual {                                \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(       \
            this, a0, a1, a2, a3, a4);                                              \
    }
#define FAUX_CPP_FWD_6(Cls, meth, cfn, qual)                                        \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth(                                 \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<0> a0,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<1> a1,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<2> a2,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<3> a3,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<4> a4,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<5> a5) qual {                                \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(       \
            this, a0, a1, a2, a3, a4, a5);                                          \
    }
#define FAUX_CPP_FWD_7(Cls, meth, cfn, qual)                                        \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth(                                 \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<0> a0,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<1> a1,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<2> a2,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<3> a3,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<4> a4,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<5> a5,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<6> a6) qual {                                \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(       \
            this, a0, a1, a2, a3, a4, a5, a6);                                      \
    }

#define FAUX_CPP_FWD_S_2(Cls, meth, cfn)                                            \
    FAUX_CPP_TRAIT(Cls, meth)::Ret F_API Cls::meth(                                 \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<0> a0,                                       \
        FAUX_CPP_TRAIT(Cls, meth)::Arg<1> a1) {                                     \
        return ::faux::abi::ForwardCall<FAUX_CPP_TRAIT(Cls, meth)::Ret, cfn>(       \
            a0, a1);                                                                \
    }

#define FAUX_CPP_FWD_M(Cls, meth, cfn, arity)                                       \
    static_assert(!FAUX_CPP_TRAIT(Cls, meth)::kConst &&                             \
                      FAUX_CPP_TRAIT(Cls, meth)::kArity == (arity),                 \
                  #Cls "::" #meth " signature");                                    \
    FAUX_CPP_FWD_##arity(Cls, meth, cfn, )

#define FAUX_CPP_FWD_C(Cls, meth, cfn, arity)                                       \
    static_assert(FAUX_CPP_TRAIT(Cls, meth)::kConst &&                              \
                      FAUX_CPP_TRAIT(Cls, meth)::kArity == (arity),                 \
                  #Cls "::" #meth " signature");                                    \
    FAUX_CPP_FWD_##arity(Cls, meth, cfn, const)

#define FAUX_CPP_FWD_S(Cls, meth, cfn, arity)                                       \
    static_assert(FAUX_CPP_TRAIT(Cls, meth)::kStatic &&                             \
                      FAUX_CPP_TRAIT(Cls, meth)::kArity == (arity),                 \
                  #Cls "::" #meth " signature");                                    \
    FAUX_CPP_FWD_S_##arity(Cls, meth, cfn)
// clang-format on

#endif /* FAUXMOD_ABI_CPP_FORWARD_HPP */
