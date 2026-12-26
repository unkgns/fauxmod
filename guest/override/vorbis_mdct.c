/* Vorbis / Tremor SIMD128 IMDCT & Stereo Coupling Overrides
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Derived from the Xiph.Org Foundation libvorbis and Tremor codecs:
 *   Vorbis : Copyright (c) 2002-2020 Xiph.org Foundation
 *   Tremor : Copyright (c) 2002, Xiph.org Foundation
 * WebAssembly SIMD128 adaptation:
 *   Copyright (c) 2026 gns
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * - Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *
 * - Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * - Neither the name of the Xiph.Org Foundation nor the names of its
 * contributors may be used to endorse or promote products derived from
 * this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 * LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <wasm_simd128.h>

#define VORBIS_PI 3.14159265358979323846264338327950288

/* --------------------------------------------------------------------------
 * Vorbis I (Section 4.3.5) square-polar stereo coupling inverse
 * -------------------------------------------------------------------------- */
void FMOD_tremor_mapping_coupling(float *mag, float *ang, int n) {
    if (n <= 0) {
        return;
    }

    const v128_t vzero = wasm_f32x4_splat(0.0f);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        v128_t m = wasm_v128_load(mag + i);
        v128_t a = wasm_v128_load(ang + i);
        v128_t m_pos = wasm_f32x4_gt(m, vzero);
        v128_t a_pos = wasm_f32x4_gt(a, vzero);
        v128_t m_plus_a = wasm_f32x4_add(m, a);
        v128_t m_minus_a = wasm_f32x4_sub(m, a);

        v128_t m_when_a_le = wasm_v128_bitselect(m_plus_a, m_minus_a, m_pos);
        v128_t a_when_a_gt = wasm_v128_bitselect(m_minus_a, m_plus_a, m_pos);

        v128_t new_m = wasm_v128_bitselect(m, m_when_a_le, a_pos);
        v128_t new_a = wasm_v128_bitselect(a_when_a_gt, m, a_pos);

        wasm_v128_store(mag + i, new_m);
        wasm_v128_store(ang + i, new_a);
    }

    for (; i < n; i++) {
        float m = mag[i];
        float a = ang[i];
        if (m > 0.0f) {
            if (a > 0.0f) {
                ang[i] = m - a;
            } else {
                ang[i] = m;
                mag[i] = m + a;
            }
        } else {
            if (a > 0.0f) {
                ang[i] = m + a;
            } else {
                ang[i] = m;
                mag[i] = m - a;
            }
        }
    }
}

/* --------------------------------------------------------------------------
 * Xiph IMDCT via N/4-point unscaled complex IDFT (SoA SIMD128)
 *
 * Computes the Xiph libvorbis / Tremor IMDCT:
 *   y[m] = sum_{k=0}^{N/2 - 1} X[k] * cos(pi/(2N) * (2m + 1 + N/2) * (2k + 1))
 *
 * With M = N/4 (even power of two for N >= 16):
 *   1. Pre-twiddle: z[r] = (X[2r] - i*X[2M - 1 - 2r]) * exp(i * pi/(2N) * (1 + N/2) * (4r + 1))
 *   2. Unscaled M-point complex IDFT: Z[p] = sum_{r=0}^{M-1} z[r] * exp(+i * 2*pi*p*r / M)
 *   3. Post-twiddle: v[p] = Z[p] * exp(+i * 2*pi*p / N)
 *   4. Full N-point output:
 *        y[2p] = +Re(v[p]),  y[N/2 + 2p] = -Im(v[p])
 *        y[N/2 - 1 - 2p] = -y[2p],  y[N + N/2 - 1 - (N/2 + 2p)] = +y[N/2 + 2p]
 *      Tremor folded N/2-point output (Quarter 0 ++ Quarter 3):
 *        p < M/2:  out[2p] = +Re(v[p]), out[2M - 1 - 2p] = -Im(v[p])
 *        p >= M/2: out[2M - 1 - 2p] = -Re(v[p]), out[2p] = -Im(v[p])
 * -------------------------------------------------------------------------- */

typedef struct {
    int n;
    int m;
    float *pre_r;
    float *pre_i;
    float *post_r;
    float *post_i;
    float *tw_r;
    float *tw_i;
    uint16_t *bitrev;
} mdct_plan_t;

static float g_pre_r_256[64], g_pre_i_256[64];
static float g_post_r_256[64], g_post_i_256[64];
static float g_tw_r_256[64], g_tw_i_256[64];
static uint16_t g_bitrev_256[64];

static float g_pre_r_2048[512], g_pre_i_2048[512];
static float g_post_r_2048[512], g_post_i_2048[512];
static float g_tw_r_2048[512], g_tw_i_2048[512];
static uint16_t g_bitrev_2048[512];

static atomic_int g_tables_state = 0; /* 0 = uninit, 1 = initializing, 2 = ready */

static void init_plan_tables(int n, float *pre_r, float *pre_i,
                             float *post_r, float *post_i,
                             float *tw_r, float *tw_i, uint16_t *bitrev) {
    const int m = n >> 2;
    int log2m = 0;
    while ((1 << log2m) < m) {
        log2m++;
    }

    for (int r = 0; r < m; r++) {
        int rev = 0;
        int x = r;
        for (int b = 0; b < log2m; b++) {
            rev = (rev << 1) | (x & 1);
            x >>= 1;
        }
        bitrev[r] = (uint16_t)rev;

        double pre_ang = (VORBIS_PI / (double)(2 * n)) *
                         (double)(1 + (n >> 1)) * (double)(4 * r + 1);
        pre_r[r] = (float)cos(pre_ang);
        pre_i[r] = (float)sin(pre_ang);

        double post_ang = (2.0 * VORBIS_PI / (double)n) * (double)r;
        post_r[r] = (float)cos(post_ang);
        post_i[r] = (float)sin(post_ang);
    }

    /* Stage-packed IDFT twiddles for half = 4, 8, ..., m/2 */
    int off = 0;
    for (int half = 4; half < m; half <<= 1) {
        int step = half << 1;
        for (int k = 0; k < half; k++) {
            double ang = (2.0 * VORBIS_PI * (double)k) / (double)step;
            tw_r[off + k] = (float)cos(ang);
            tw_i[off + k] = (float)sin(ang);
        }
        off += half;
    }
}

static void ensure_fixed_tables(void) {
    if (atomic_load_explicit(&g_tables_state, memory_order_acquire) == 2) {
        return;
    }
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(&g_tables_state, &expected, 1,
                                                memory_order_acq_rel, memory_order_acquire)) {
        init_plan_tables(256, g_pre_r_256, g_pre_i_256, g_post_r_256, g_post_i_256,
                         g_tw_r_256, g_tw_i_256, g_bitrev_256);
        init_plan_tables(2048, g_pre_r_2048, g_pre_i_2048, g_post_r_2048, g_post_i_2048,
                         g_tw_r_2048, g_tw_i_2048, g_bitrev_2048);
        atomic_store_explicit(&g_tables_state, 2, memory_order_release);
    } else {
        while (atomic_load_explicit(&g_tables_state, memory_order_acquire) != 2) {
            /* brief spin during one-time init */
        }
    }
}

/* Fused radix-4 first two stages (len=2 and len=4) + SIMD128 stages (half >= 4) */
static void idft_soa_simd(float *restrict zr, float *restrict zi, int m,
                          const float *restrict tw_r, const float *restrict tw_i) {
    /* Fused len=2 + len=4 radix-4 pass (W_4^1 = +i for IDFT) */
    for (int i = 0; i < m; i += 4) {
        float a0r = zr[i + 0], a0i = zi[i + 0];
        float a1r = zr[i + 1], a1i = zi[i + 1];
        float a2r = zr[i + 2], a2i = zi[i + 2];
        float a3r = zr[i + 3], a3i = zi[i + 3];

        float s0r = a0r + a1r, s0i = a0i + a1i;
        float d0r = a0r - a1r, d0i = a0i - a1i;
        float s1r = a2r + a3r, s1i = a2i + a3i;
        float d1r = a2r - a3r, d1i = a2i - a3i;

        /* +i * (d1r + i*d1i) = -d1i + i*d1r */
        zr[i + 0] = s0r + s1r;
        zi[i + 0] = s0i + s1i;
        zr[i + 1] = d0r - d1i;
        zi[i + 1] = d0i + d1r;
        zr[i + 2] = s0r - s1r;
        zi[i + 2] = s0i - s1i;
        zr[i + 3] = d0r + d1i;
        zi[i + 3] = d0i - d1r;
    }

    int off = 0;
    for (int half = 4; half < m; half <<= 1) {
        int step = half << 1;
        const float *wr_base = tw_r + off;
        const float *wi_base = tw_i + off;
        for (int base = 0; base < m; base += step) {
            float *ar_p = zr + base;
            float *ai_p = zi + base;
            float *br_p = ar_p + half;
            float *bi_p = ai_p + half;
            for (int k = 0; k < half; k += 4) {
                v128_t ar = wasm_v128_load(ar_p + k);
                v128_t ai = wasm_v128_load(ai_p + k);
                v128_t br = wasm_v128_load(br_p + k);
                v128_t bi = wasm_v128_load(bi_p + k);
                v128_t wr = wasm_v128_load(wr_base + k);
                v128_t wi = wasm_v128_load(wi_base + k);

                v128_t tr = wasm_f32x4_sub(wasm_f32x4_mul(br, wr), wasm_f32x4_mul(bi, wi));
                v128_t ti = wasm_f32x4_add(wasm_f32x4_mul(br, wi), wasm_f32x4_mul(bi, wr));

                wasm_v128_store(ar_p + k, wasm_f32x4_add(ar, tr));
                wasm_v128_store(ai_p + k, wasm_f32x4_add(ai, ti));
                wasm_v128_store(br_p + k, wasm_f32x4_sub(ar, tr));
                wasm_v128_store(bi_p + k, wasm_f32x4_sub(ai, ti));
            }
        }
        off += half;
    }
}

static void mdct_core_with_plan(const mdct_plan_t *plan, const float *in,
                                float *zr, float *zi) {
    const int m = plan->m;
    const int half_n = m << 1;
    const float *pre_r = plan->pre_r;
    const float *pre_i = plan->pre_i;
    const uint16_t *bitrev = plan->bitrev;

    /* Pre-twiddle + bit-reversal scatter into SoA arrays (4 inputs per iter) */
    for (int r = 0; r < m; r += 4) {
        /* Load 8 contiguous floats from front and 8 from back */
        v128_t f0 = wasm_v128_load(in + (2 * r));
        v128_t f1 = wasm_v128_load(in + (2 * r + 4));
        v128_t xr = wasm_i32x4_shuffle(f0, f1, 0, 2, 4, 6);

        /* Odd indices from back: half_n - 1 - 2*(r+0..3) */
        const int bbase = half_n - 8 - 2 * r;
        v128_t b0 = wasm_v128_load(in + bbase);
        v128_t b1 = wasm_v128_load(in + bbase + 4);
        /* Reverse odd lanes: b1[3]=half_n-1-2r, b1[1]=half_n-3-2r, b0[3]=half_n-5-2r, b0[1]=half_n-7-2r */
        v128_t xodd = wasm_i32x4_shuffle(b1, b0, 3, 1, 7, 5);
        v128_t xi = wasm_f32x4_neg(xodd);

        v128_t pr = wasm_v128_load(pre_r + r);
        v128_t pi = wasm_v128_load(pre_i + r);

        v128_t tr = wasm_f32x4_sub(wasm_f32x4_mul(xr, pr), wasm_f32x4_mul(xi, pi));
        v128_t ti = wasm_f32x4_add(wasm_f32x4_mul(xr, pi), wasm_f32x4_mul(xi, pr));

        int d0 = bitrev[r + 0];
        int d1 = bitrev[r + 1];
        int d2 = bitrev[r + 2];
        int d3 = bitrev[r + 3];
        zr[d0] = wasm_f32x4_extract_lane(tr, 0);
        zi[d0] = wasm_f32x4_extract_lane(ti, 0);
        zr[d1] = wasm_f32x4_extract_lane(tr, 1);
        zi[d1] = wasm_f32x4_extract_lane(ti, 1);
        zr[d2] = wasm_f32x4_extract_lane(tr, 2);
        zi[d2] = wasm_f32x4_extract_lane(ti, 2);
        zr[d3] = wasm_f32x4_extract_lane(tr, 3);
        zi[d3] = wasm_f32x4_extract_lane(ti, 3);
    }

    idft_soa_simd(zr, zi, m, plan->tw_r, plan->tw_i);

    /* Post-twiddle in-place in SoA arrays: v = Z * exp(+i * 2*pi*p / N) */
    const float *post_r = plan->post_r;
    const float *post_i = plan->post_i;
    for (int p = 0; p < m; p += 4) {
        v128_t r = wasm_v128_load(zr + p);
        v128_t i = wasm_v128_load(zi + p);
        v128_t pr = wasm_v128_load(post_r + p);
        v128_t pi = wasm_v128_load(post_i + p);

        v128_t vr = wasm_f32x4_sub(wasm_f32x4_mul(r, pr), wasm_f32x4_mul(i, pi));
        v128_t vi = wasm_f32x4_add(wasm_f32x4_mul(r, pi), wasm_f32x4_mul(i, pr));

        wasm_v128_store(zr + p, vr);
        wasm_v128_store(zi + p, vi);
    }
}

void FMOD_tremor_mdct_backward(int blocktype, float *data) {
    ensure_fixed_tables();

    mdct_plan_t plan;
    if (blocktype == 0) {
        plan.n = 256;
        plan.m = 64;
        plan.pre_r = g_pre_r_256;
        plan.pre_i = g_pre_i_256;
        plan.post_r = g_post_r_256;
        plan.post_i = g_post_i_256;
        plan.tw_r = g_tw_r_256;
        plan.tw_i = g_tw_i_256;
        plan.bitrev = g_bitrev_256;
    } else {
        plan.n = 2048;
        plan.m = 512;
        plan.pre_r = g_pre_r_2048;
        plan.pre_i = g_pre_i_2048;
        plan.post_r = g_post_r_2048;
        plan.post_i = g_post_i_2048;
        plan.tw_r = g_tw_r_2048;
        plan.tw_i = g_tw_i_2048;
        plan.bitrev = g_bitrev_2048;
    }

    float zr[512];
    float zi[512];
    mdct_core_with_plan(&plan, data, zr, zi);

    /* Pack Quarter 0 [0..M-1] and Quarter 3 [M..2M-1] directly into data[0..2M-1] */
    const int m = plan.m;
    const int half_m = m >> 1;
    for (int p = 0; p < half_m; p += 4) {
        /* First half of p: even indices in Quarter 0 (+vr), reversed odd indices in Quarter 3 (-vi) */
        v128_t vr_lo = wasm_v128_load(zr + p);
        v128_t vi_lo = wasm_f32x4_neg(wasm_v128_load(zi + p));

        /* Second half of p (mirror p2 = m - 4 - p..m - 1 - p):
         * p2 gives odd indices in Quarter 0 (-vr[p2]) and even indices in Quarter 3 (-vi[p2]) */
        int p2 = m - 4 - p;
        v128_t vr_hi_rev = wasm_f32x4_neg(wasm_i32x4_shuffle(
            wasm_v128_load(zr + p2), wasm_v128_load(zr + p2), 3, 2, 1, 0));

        /* Interleave Quarter 0: (vr_lo[0], vr_hi_rev[0], vr_lo[1], vr_hi_rev[1]) ... */
        v128_t q0_a = wasm_i32x4_shuffle(vr_lo, vr_hi_rev, 0, 4, 1, 5);
        v128_t q0_b = wasm_i32x4_shuffle(vr_lo, vr_hi_rev, 2, 6, 3, 7);
        wasm_v128_store(data + 2 * p, q0_a);
        wasm_v128_store(data + 2 * p + 4, q0_b);

        /* Quarter 3 at index 2*p2..2*p2+7:
         * even indices = -vi[p2 + 0..3], odd indices = -vi[m - 1 - (p2 + 0..3)] = -vi_lo reversed! */
        v128_t vi_hi = wasm_f32x4_neg(wasm_v128_load(zi + p2));
        v128_t vi_lo_rev = wasm_i32x4_shuffle(vi_lo, vi_lo, 3, 2, 1, 0);
        v128_t q3_a = wasm_i32x4_shuffle(vi_hi, vi_lo_rev, 0, 4, 1, 5);
        v128_t q3_b = wasm_i32x4_shuffle(vi_hi, vi_lo_rev, 2, 6, 3, 7);
        wasm_v128_store(data + 2 * p2, q3_a);
        wasm_v128_store(data + 2 * p2 + 4, q3_b);
    }
}

static void unpack_full_mdct(float *out, const float *zr, const float *zi, int n) {
    const int m = n >> 2;
    const int half_n = n >> 1;

    /* Half 0 [0..N/2-1]: even 2p = +vr[p], odd N/2 - 1 - 2p = -vr[p]
     * Half 1 [N/2..N-1]: even N/2 + 2p = -vi[p], odd N - 1 - 2p = -vi[p] */
    for (int p = 0; p < m; p += 4) {
        v128_t vr_lo = wasm_v128_load(zr + p);
        v128_t vi_lo = wasm_f32x4_neg(wasm_v128_load(zi + p));

        int p2 = m - 4 - p;
        v128_t vr_hi_neg_rev = wasm_f32x4_neg(wasm_i32x4_shuffle(
            wasm_v128_load(zr + p2), wasm_v128_load(zr + p2), 3, 2, 1, 0));
        v128_t vi_hi_rev = wasm_f32x4_neg(wasm_i32x4_shuffle(
            wasm_v128_load(zi + p2), wasm_v128_load(zi + p2), 3, 2, 1, 0));

        v128_t h0_a = wasm_i32x4_shuffle(vr_lo, vr_hi_neg_rev, 0, 4, 1, 5);
        v128_t h0_b = wasm_i32x4_shuffle(vr_lo, vr_hi_neg_rev, 2, 6, 3, 7);
        wasm_v128_store(out + 2 * p, h0_a);
        wasm_v128_store(out + 2 * p + 4, h0_b);

        v128_t h1_a = wasm_i32x4_shuffle(vi_lo, vi_hi_rev, 0, 4, 1, 5);
        v128_t h1_b = wasm_i32x4_shuffle(vi_lo, vi_hi_rev, 2, 6, 3, 7);
        wasm_v128_store(out + half_n + 2 * p, h1_a);
        wasm_v128_store(out + half_n + 2 * p + 4, h1_b);
    }
}

void FMOD_mdct_backward(const void *init, const float *in, float *out) {
    if (!init || !in || !out) {
        return;
    }
    const int n = ((const int *)init)[0];
    if (n < 16 || (n & (n - 1)) != 0 || n > 8192) {
        return;
    }

    if (n == 256 || n == 2048) {
        ensure_fixed_tables();
        mdct_plan_t plan;
        if (n == 256) {
            plan.n = 256;
            plan.m = 64;
            plan.pre_r = g_pre_r_256;
            plan.pre_i = g_pre_i_256;
            plan.post_r = g_post_r_256;
            plan.post_i = g_post_i_256;
            plan.tw_r = g_tw_r_256;
            plan.tw_i = g_tw_i_256;
            plan.bitrev = g_bitrev_256;
        } else {
            plan.n = 2048;
            plan.m = 512;
            plan.pre_r = g_pre_r_2048;
            plan.pre_i = g_pre_i_2048;
            plan.post_r = g_post_r_2048;
            plan.post_i = g_post_i_2048;
            plan.tw_r = g_tw_r_2048;
            plan.tw_i = g_tw_i_2048;
            plan.bitrev = g_bitrev_2048;
        }
        float zr[512];
        float zi[512];
        mdct_core_with_plan(&plan, in, zr, zi);
        unpack_full_mdct(out, zr, zi, n);
        return;
    }

    /* Generic power-of-two fallback (16 <= n <= 8192, e.g. 64, 128, 512, 1024, 4096, 8192) */
    const int m = n >> 2;
    const int half_n = n >> 1;
    int log2m = 0;
    while ((1 << log2m) < m) {
        log2m++;
    }

    float zr[2048];
    float zi[2048];
    float tw_r[2048];
    float tw_i[2048];

    for (int r = 0; r < m; r++) {
        int rev = 0;
        int x = r;
        for (int b = 0; b < log2m; b++) {
            rev = (rev << 1) | (x & 1);
            x >>= 1;
        }
        double ang = (VORBIS_PI / (double)(2 * n)) *
                     (double)(1 + half_n) * (double)(4 * r + 1);
        float c = (float)cos(ang);
        float s = (float)sin(ang);
        float xr = in[2 * r];
        float xi = -in[half_n - 1 - 2 * r];
        zr[rev] = xr * c - xi * s;
        zi[rev] = xr * s + xi * c;
    }

    int off = 0;
    for (int half = 4; half < m; half <<= 1) {
        int step = half << 1;
        for (int k = 0; k < half; k++) {
            double ang = (2.0 * VORBIS_PI * (double)k) / (double)step;
            tw_r[off + k] = (float)cos(ang);
            tw_i[off + k] = (float)sin(ang);
        }
        off += half;
    }

    idft_soa_simd(zr, zi, m, tw_r, tw_i);

    for (int p = 0; p < m; p++) {
        double ang = (2.0 * VORBIS_PI / (double)n) * (double)p;
        float c = (float)cos(ang);
        float s = (float)sin(ang);
        float r = zr[p];
        float i = zi[p];
        zr[p] = r * c - i * s;
        zi[p] = r * s + i * c;
    }

    unpack_full_mdct(out, zr, zi, n);
}
