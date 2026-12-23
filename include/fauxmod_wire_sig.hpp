/* fauxmod_wire_sig.hpp - type-level wire signature descriptors shared by Host & Guest.
 * SPDX-License-Identifier: Zlib
 */
#ifndef FAUXMOD_WIRE_SIG_HPP
#define FAUXMOD_WIRE_SIG_HPP

#include "fauxmod_wire.h"

/* Forward declarations of opaque FMOD object tags (matching vendor fmod*.h). */
struct FMOD_SYSTEM;
struct FMOD_CHANNEL;
struct FMOD_CHANNELGROUP;
struct FMOD_SOUND;
struct FMOD_SOUNDGROUP;
struct FMOD_STUDIO_SYSTEM;
struct FMOD_STUDIO_BANK;
struct FMOD_STUDIO_EVENTDESCRIPTION;
struct FMOD_STUDIO_EVENTINSTANCE;
struct FMOD_STUDIO_BUS;
struct FMOD_STUDIO_VCA;

namespace faux::wire::sig {

/* Return kind tags */
struct WireResult {}; /* int32_t FMOD_RESULT; trap fallback = FMOD_ERR_INTERNAL */
struct WireBool {};   /* int32_t 0/1 boolean; trap fallback = 0                 */
struct WireVoid {};   /* void                                                   */

/* Argument role descriptors (all map to 32-bit WASM offsets across the wire) */
// clang-format off
template <typename Tag> struct Handle {};    /* Guest: Tag*        | Host: GuestHandle<Tag>               */
template <typename Tag> struct HandlePtr {}; /* Guest: Tag**       | Host: GuestPtr<GuestHandle<Tag>>     */
template <typename T>   struct Ptr {};       /* Guest: T*          | Host: GuestPtr<T>                    */
template <typename T>   struct CPtr {};      /* Guest: const T*    | Host: GuestPtr<const T>              */
// clang-format on

} // namespace faux::wire::sig

#endif /* FAUXMOD_WIRE_SIG_HPP */
