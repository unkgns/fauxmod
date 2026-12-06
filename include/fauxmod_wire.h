/* fauxmod_wire.h - canonical cross-boundary wire ABI shared between Host and Guest.
 *
 * Cross-boundary structs in this header use explicit fixed-width integer and
 * floating-point fields verified by compile-time size assertions on both LP64
 * and wasm32.
 *
 * SPDX-License-Identifier: Zlib
 */
#ifndef FAUXMOD_WIRE_H
#define FAUXMOD_WIRE_H

#include <stdint.h>

#ifdef __cplusplus
#define FAUX_WIRE_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
extern "C" {
#else
#define FAUX_WIRE_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#define FAUX_WIRE_MAGIC            0x58574d46u /* 'FMWX' */
#define FAUX_WIRE_PROTOCOL_VERSION 1u

/* Sample formats shared with fauxmod.h FAUXMOD_SAMPLE_* */
enum {
    FAUX_WIRE_PCM16   = 0,
    FAUX_WIRE_PCM24   = 1,
    FAUX_WIRE_PCM32   = 2,
    FAUX_WIRE_FLOAT32 = 3
};

/* Guest unsupported facility tags */
enum {
    FAUX_WIRE_TAG_ASM_CONST = 1
};

/* Canonical Studio stop modes */
enum {
    FAUX_WIRE_STOP_ALLOWFADEOUT = 0,
    FAUX_WIRE_STOP_IMMEDIATE    = 1
};

/* Canonical Studio load memory modes */
enum {
    FAUX_WIRE_LOAD_MEMORY       = 0,
    FAUX_WIRE_LOAD_MEMORY_POINT = 1
};

/* Canonical parameter flags (matching 2.x FMOD_STUDIO_PARAMETER_FLAGS) */
enum {
    FAUX_WIRE_PARAM_READONLY  = (1u << 0),
    FAUX_WIRE_PARAM_AUTOMATIC = (1u << 1),
    FAUX_WIRE_PARAM_GLOBAL    = (1u << 2),
    FAUX_WIRE_PARAM_DISCRETE  = (1u << 3),
    FAUX_WIRE_PARAM_LABELED   = (1u << 4)
};

typedef struct faux_wire_abi_info {
    uint32_t magic;
    uint32_t wire_version;
    uint32_t sdk_version;
    uint32_t has_threads;
} faux_wire_abi_info;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_abi_info) == 16, "faux_wire_abi_info size");

typedef struct faux_wire_guid {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t  data4[8];
} faux_wire_guid;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_guid) == 16, "faux_wire_guid size");

typedef struct faux_wire_vec3 {
    float x;
    float y;
    float z;
} faux_wire_vec3;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_vec3) == 12, "faux_wire_vec3 size");

typedef struct faux_wire_3d_attributes {
    faux_wire_vec3 position;
    faux_wire_vec3 velocity;
    faux_wire_vec3 forward;
    faux_wire_vec3 up;
} faux_wire_3d_attributes;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_3d_attributes) == 48, "faux_wire_3d_attributes size");

typedef struct faux_wire_param_id {
    uint32_t data1;
    uint32_t data2;
} faux_wire_param_id;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_param_id) == 8, "faux_wire_param_id size");

typedef struct faux_wire_param_desc {
    uint32_t           name_gptr; /* Guest linear-memory offset of const char* */
    int32_t            index;     /* 0-based parameter index */
    faux_wire_param_id id;        /* 2.x parameter ID ({index, 0} on 1.10) */
    float              minimum;
    float              maximum;
    float              defaultvalue;
    int32_t            type;      /* FMOD_STUDIO_PARAMETER_TYPE (0..9) */
    uint32_t           flags;     /* FAUX_WIRE_PARAM_* bitmask */
    uint32_t           reserved;
    faux_wire_guid     guid;
} faux_wire_param_desc;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_param_desc) == 56, "faux_wire_param_desc size");

typedef struct faux_wire_cpu_usage {
    float dsp;
    float stream;
    float geometry;
    float update;
    float convolution1;
    float convolution2;
    float studio;
    float reserved;
} faux_wire_cpu_usage;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_cpu_usage) == 32, "faux_wire_cpu_usage size");

typedef struct faux_wire_buffer_info {
    int32_t currentusage;
    int32_t peakusage;
    int32_t capacity;
    int32_t stallcount;
    float   stalltime;
} faux_wire_buffer_info;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_buffer_info) == 20, "faux_wire_buffer_info size");

typedef struct faux_wire_buffer_usage {
    faux_wire_buffer_info studiocommandqueue;
    faux_wire_buffer_info studiohandle;
} faux_wire_buffer_usage;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_buffer_usage) == 40, "faux_wire_buffer_usage size");

typedef struct faux_wire_driver_info {
    faux_wire_guid guid;
    int32_t        systemrate;
    int32_t        speakermode;
    int32_t        speakermodechannels;
    int32_t        reserved;
} faux_wire_driver_info;
FAUX_WIRE_STATIC_ASSERT(sizeof(faux_wire_driver_info) == 32, "faux_wire_driver_info size");

#ifdef __cplusplus
}
#endif

#endif /* FAUXMOD_WIRE_H */
