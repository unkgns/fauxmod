/* abi_symbols.cpp - Dynamic & static symbol lookup resolvers (clrhost / dl-shim).
 * SPDX-License-Identifier: MIT
 */
#include "../core/core_internal.hpp"

#include <string_view>

extern "C" void FMOD_SDL_Register(FMOD_SYSTEM *system);

namespace faux {

static const SymEntry g_sdl_syms[] = {
    { "FMOD_SDL_Register", reinterpret_cast<void *>(FMOD_SDL_Register) },
};

std::span<const SymEntry> TableSdl() { return g_sdl_syms; }

static void *FindInTable(std::span<const SymEntry> tab, const char *name) {
    if (!name) return nullptr;
    std::string_view target(name);
    for (const auto &[sym, addr] : tab) {
        if (sym == target) return addr;
    }
    return nullptr;
}

static bool MatchDsoBase(std::string_view dso, std::string_view base) {
    if (dso.starts_with("lib")) dso.remove_prefix(3);
    if (!dso.starts_with(base)) return false;
    dso.remove_prefix(base.size());
    if (dso.starts_with('L')) dso.remove_prefix(1);
    return dso.empty() || dso == ".so" || dso.starts_with(".so.");
}

} // namespace faux

extern "C" {

FAUX_PUBLIC void *getsym_fauxmod(const char *name) {
    return faux::FindInTable(faux::TableCore(), name);
}

FAUX_PUBLIC void *getsym_fauxmodStudio(const char *name) {
    return faux::FindInTable(faux::TableStudio(), name);
}

FAUX_PUBLIC void *getsym_fauxmodSdl(const char *name) {
    return faux::FindInTable(faux::TableSdl(), name);
}

FAUX_PUBLIC void *fauxmod_lookup(const char *dso, const char *name) {
    if (!name) return nullptr;

    static constexpr struct {
        std::string_view base;
        void *(*resolve)(const char *);
    } kProviders[] = {
        { "fmodstudio", getsym_fauxmodStudio },
        { "fmod",       getsym_fauxmod       },
        { "fmod_SDL",   getsym_fauxmodSdl    },
    };

    if (dso && dso[0]) {
        for (const auto &[base, resolve] : kProviders) {
            if (faux::MatchDsoBase(dso, base)) return resolve(name);
        }
    }

    for (const auto &[_, resolve] : kProviders) {
        if (void *sym = resolve(name)) return sym;
    }
    return nullptr;
}

} // extern "C"
