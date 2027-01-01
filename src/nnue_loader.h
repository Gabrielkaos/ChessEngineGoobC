// SPDX-License-Identifier: GPL-3.0-or-later AND AGPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes

/*
 * nnue_loader.h / nnue_loader.c
 * ==============================
 * NNUE inference for GOOB.
 *
 * Architecture and SIMD inference adapted from:
 *   Schoenemann (https://github.com/Jochengehtab/Schoenemann)
 *   Copyright (c) Jochen Gehtab
 *   Licensed under GNU Affero General Public License v3.0 (AGPL-3.0).
 *
 * Adaptations for GOOB:
 *   - Adapted data structures, integration hooks, and accumulator management
 *     for GOOB's board representation and search by Gabriel Montes.
 *   - Added perspective horizontal king mirroring (NNUE_MIRROR), 4 factorized
 *     perspective king buckets (NNUE_KING_BUCKETS), per-thread Finny table
 *     accumulator caching (pos->search->nnue_cache), and GOOBNNUE v2 format
 *     trailer verification.
 *   - Network weights and training data independently generated and trained
 *     by Gabriel Montes.
 *
 * NNUE Details — Schoenemann-0.5.0 Architecture + King Mirroring + 4 King Buckets:
 *
 *   - 768 * NNUE_KING_BUCKETS perspective-aware input features
 *     (4 king buckets x 2 colors x 6 piece types x 64 squares = 3,072 features).
 *   - Perspective Horizontal King Mirroring (NNUE_MIRROR, default 1):
 *     When a perspective's own king is on files e..h ((king_sq & 7) >= 4), all
 *     piece squares for that perspective are horizontally mirrored (flip = 7,
 *     sq ^= flip), folding king files into a..d (so e.g. g1 and c1 both map to c1).
 *   - Perspective King Buckets (NNUE_KING_BUCKETS, default 4):
 *     Each perspective selects a bucket in 0..3 from its own king's relative
 *     square (NNUE_KingBucket[rel_ksq]: 0=castled corner a1,b1,g1,h1;
 *     1=back-rank center c1..f1; 2=2nd rank a2..h2; 3=ranks 3..8).
 *     King moves that stay within the same (flip, bucket) pair are ordinary O(1)
 *     1-add/1-sub incremental updates. Moves where a king crosses a mirror or
 *     bucket boundary set dp->refresh[side] and trigger a single-perspective
 *     Finny-table differential refresh against pos->search->nnue_cache.
 *   - Threat inputs (NNUE_THREATS, default 0 = off): for every non-king piece, which enemy
 *     piece types attack it and whether an own pawn defends it.
 *       index = code * 768 + color * 384 + piece * 64 + (sq ^ flip)   (no king bucket)
 *       code 0..5 = attacked by P N B R Q K, 6 = defended by a pawn; 5,376 features
 *     Rows are int8 at scale QA and feed only the first NNUE_THR_WIDTH (512) neurons.
 *     Each accumulator keeps the bitboards its inputs came from (NNUE_State), so an
 *     update from any computed ancestor or Finny entry is the XOR of two states.
 *   - Dual accumulators per position:
 *       acc[WHITE]: bucket_w * 768 + color * 384 + piece * 64 + (sq ^ flip_w)
 *       acc[BLACK]: bucket_b * 768 + (color ^ 1) * 384 + piece * 64 + ((sq ^ 56) ^ flip_b)
 *     Width: 1024 (int16_t)
 *   - Activation: Squared Clipped ReLU (SCReLU):
 *       clamp(x, 0, QA)^2 where QA = 255
 *   - Direct 8-bucket output layer:
 *       bucket = clamp((pieces - 2) / 4, 0, 7)
 *       Concatenates [us_acc | them_acc] (2048 values) and evaluates dot product
 *       into the active material bucket's weights (int16_t) + bias.
 *   - Fully quantized integer forward pass (AVX2 / AVX-512 SIMD):
 *       eval = sum(screlu * weight) / QA + bias
 *       eval = eval * scale / (QA * QB)   [scale=400, QA=255, QB=64]
 *   - Net file (4 king buckets, threat set 7): 9,078,848 bytes. In order: ft_w and ft_b
 *     (int16), thr_w (int8), out_w and out_b (int16), 48-byte GOOBNNUE trailer. Version 5
 *     sets flag bit 3 and stores the threat set and width / 64 in the first two reserved
 *     bytes. Without threats (v2/v3) thr_w is absent: 6,326,336 bytes.
 *   - Architecture trailer validation: nnue_init() verifies the 48-byte trailer
 *     (mirror flag, king_buckets, hidden_size, output_buckets, threats) against compiled
 *     constants and refuses mismatched networks.
 *
 * Build notes (these matter for speed):
 *   - Compile with -O3 -march=native (or at least -mavx2 -mbmi2 -mpopcnt).
 *     Without -mavx2 the AVX2 kernels are reached through a runtime check and
 *     cannot be inlined, and COUNTBIT may fall back to a software popcount.
 *   - On CPUs with AVX-512BW (Zen 4/5, Ice Lake and newer server/mobile parts),
 *     -march=native enables the 512-bit kernels below automatically.
 *   - Accumulators are accessed with unaligned loads/stores, so misalignment
 *     can no longer crash, but keep them 64-byte aligned for full speed.
 */

#ifndef NNUE_LOADER_H
#define NNUE_LOADER_H

#include "defs.h"
#include "board.h"
#include "bitboards.h"

/* ── Public API ──────────────────────────────────────────────────────────── */

/* Load weights from binary file or embedded network. Returns 1 on success, 0 on failure.
 * If path is NULL, "<empty>", or "default", loads the embedded network.
 * If path is a valid file, loads the custom network from that file.
 * On failure, a previously loaded network (if any) stays active. */
int nnue_init(const char *path);

/* Full rebuild of pos->search->nnue_accumulators[ply] for both perspectives. */
void nnue_refresh_accumulator(S_BOARD *pos);

/* Invalidate all per-thread Finny accumulator caches (called on ucinewgame and EvalFile). */
void nnue_clear_caches(void);

/* Evaluate board position using NNUE.
 * Returns centipawns from the SIDE-TO-MOVE's perspective.
 * Works without a search context (pos->search == NULL) and beyond MAXDEPTH,
 * by computing a fresh, uncached evaluation in those cases. */
int nnue_eval(S_BOARD *pos);

/* True after successful nnue_init */
extern int nnue_loaded;

#if NNUE_KING_BUCKETS == 8
static const uint8_t NNUE_KingBucket[64] = {
    0, 0, 1, 1, 1, 1, 0, 0,
    2, 2, 3, 3, 3, 3, 2, 2,
    4, 4, 4, 4, 4, 4, 4, 4,
    5, 5, 5, 5, 5, 5, 5, 5,
    6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6,
    7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7,
};
#elif NNUE_KING_BUCKETS == 4
static const uint8_t NNUE_KingBucket[64] = {
    0, 0, 1, 1, 1, 1, 0, 0,
    2, 2, 2, 2, 2, 2, 2, 2,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
};
#elif NNUE_KING_BUCKETS != 1
#error "Unsupported NNUE_KING_BUCKETS (expected 1, 4, or 8)"
#endif

static inline uint8_t nnue_sq_flip(int sq) {
#if NNUE_MIRROR
    return ((sq & 7) >= 4) ? 7 : 0;
#else
    (void)sq;
    return 0;
#endif
}

static inline uint8_t nnue_sq_bucket(int us, int sq) {
#if NNUE_KING_BUCKETS > 1
    int rel = (us == WHITE) ? sq : (sq ^ 56);
    return NNUE_KingBucket[rel];
#else
    (void)us;
    (void)sq;
    return 0;
#endif
}

static inline int nnue_king_needs_refresh(int side, int from, int to) {
    return (nnue_sq_flip(from) != nnue_sq_flip(to)) ||
           (nnue_sq_bucket(side, from) != nnue_sq_bucket(side, to));
}

#endif /* NNUE_LOADER_H */


/* ═══════════════════════════════════════════════════════════════════════════
 * IMPLEMENTATION  –  define NNUE_IMPLEMENTATION in exactly one .c file
 *                    (nnue_loader.c defines this).
 * ═══════════════════════════════════════════════════════════════════════════ */
#ifdef NNUE_IMPLEMENTATION

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#if defined(_WIN32)
#include <malloc.h>
#endif
#include "cpu.h"
#if defined(__linux__)
#include <sys/mman.h>
#endif

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define NNUE_ARCH_X86 1
#endif

/* Build with -DNNUE_NO_SIMD to force the scalar reference path (debugging). */
#if defined(NNUE_ARCH_X86) && (defined(__GNUC__) || defined(__clang__)) && !defined(NNUE_NO_SIMD)
#include <immintrin.h>
#if defined(__AVX512BW__)
#define NNUE_USE_AVX512 1            /* compile-time selected, no dispatch   */
#elif defined(UNIVERSAL_BUILD)
#define NNUE_USE_AVX512 1            /* compile AVX-512 kernels via target attr */
#define NNUE_HAVE_AVX2_DISPATCH 1    /* compile AVX2 kernels via target attr    */
#define NNUE_UNIVERSAL 1
#else
#define NNUE_HAVE_AVX2_DISPATCH 1    /* AVX2 if compiled in or detected      */
#endif
#endif

/* ARM64 (Apple Silicon, aarch64 Linux): hand-written NEON accumulator and
 * output-layer kernels. */
#if (defined(__aarch64__) || defined(_M_ARM64)) && defined(__ARM_NEON) && !defined(NNUE_NO_SIMD)
#include <arm_neon.h>
#define NNUE_USE_NEON 1
#endif

#if defined(__GNUC__) || defined(__clang__)
#define NNUE_UNROLL _Pragma("GCC unroll 16")
#define NNUE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NNUE_UNROLL
#define NNUE_NOINLINE __declspec(noinline)
#else
#define NNUE_UNROLL
#define NNUE_NOINLINE
#endif

#if defined(_MSC_VER)
#define NNUE_RESTRICT __restrict
#else
#define NNUE_RESTRICT restrict
#endif

#if defined(NNUE_USE_AVX512)
#if defined(__AVX512BW__)
#define NNUE_AVX512_FN
#else
#define NNUE_AVX512_FN __attribute__((target("avx512bw,avx512f,avx512vl,avx512dq")))
#endif
#endif

/* AVX2 kernels get a target attribute only when the whole build is not
 * already AVX2, so that -mavx2 / -march=native builds can inline them. */
#if defined(NNUE_HAVE_AVX2_DISPATCH) && !defined(__AVX2__)
#define NNUE_AVX2_FN __attribute__((target("avx2")))
#else
#define NNUE_AVX2_FN
#endif

static inline int cpu_supports_avx2(void) {
#if defined(__AVX2__)
    return 1;
#elif defined(NNUE_HAVE_AVX2_DISPATCH)
    static int cached = -1;
    if (cached < 0) {
        __builtin_cpu_init();
        cached = __builtin_cpu_supports("avx2") ? 1 : 0;
    }
    return cached;
#else
    return 0;
#endif
}

/* ── Network Architecture Constants ─────────────────────────────────────── */
#define NNUE_INPUT_SIZE        768
#ifndef NNUE_HIDDEN_SIZE
#define NNUE_HIDDEN_SIZE       1024
#endif
#ifndef NNUE_PAIRWISE
#define NNUE_PAIRWISE          0
#endif
#if NNUE_PAIRWISE
#define NNUE_HALF_HIDDEN       (NNUE_HIDDEN_SIZE / 2)
#define NNUE_OUT_DIM           NNUE_HIDDEN_SIZE
#else
#define NNUE_OUT_DIM           (NNUE_HIDDEN_SIZE * 2)
#endif
#define NNUE_OUTPUT_BUCKETS    8
#define NNUE_SCALE             400
#define NNUE_QA                255
#define NNUE_QB                64
#define NNUE_REFRESH_THRESHOLD 32

#ifndef NNUE_MIRROR
#define NNUE_MIRROR            1
#endif
#ifndef NNUE_KING_BUCKETS
#define NNUE_KING_BUCKETS      4
#endif

#define NNUE_FT_SIZE           (NNUE_KING_BUCKETS * NNUE_INPUT_SIZE)

/* The fast SCReLU/Pairwise kernel computes (w * v) in int16 before the madd, with
 * v in [0, QA]. That product only fits if |w| <= 128 (128 * 255 = 32640),
 * i.e. |float weight| <= ~2.0. Nets trained without weight clipping can
 * exceed this; they are detected at load time and use the exact kernel. */
#define NNUE_FAST_OUT_W_LIMIT  128

/* Trailing bytes bullet / GOOBNNUE v2/v3 appends to pad the file to a multiple of 64. */
#define NNUE_BULLET_PADDING    48

#define NNUE_TOTAL_SHORTS      (NNUE_FT_SIZE * NNUE_HIDDEN_SIZE + \
                                NNUE_HIDDEN_SIZE + \
                                NNUE_OUTPUT_BUCKETS * NNUE_OUT_DIM + \
                                NNUE_OUTPUT_BUCKETS)

#if NNUE_THREATS
#define NNUE_THR_SIZE          (NNUE_THR_CODES * NNUE_INPUT_SIZE)
typedef int8_t NNUE_ThrT;
#define NNUE_THR_BYTES         ((size_t)NNUE_THR_SIZE * NNUE_THR_WIDTH)
#else
#define NNUE_THR_BYTES         ((size_t)0)
#endif

typedef struct {
    ALIGN64 int16_t ft_w[NNUE_FT_SIZE * NNUE_HIDDEN_SIZE];
    ALIGN64 int16_t ft_b[NNUE_HIDDEN_SIZE];
#if NNUE_THREATS
    ALIGN64 NNUE_ThrT thr_w[NNUE_THR_SIZE * NNUE_THR_WIDTH];
#endif
    ALIGN64 int16_t out_w[NNUE_OUTPUT_BUCKETS][NNUE_OUT_DIM];
    ALIGN64 int16_t out_b[NNUE_OUTPUT_BUCKETS];
#if NNUE_THREATS
    ALIGN64 int8_t out_w8[NNUE_OUTPUT_BUCKETS][NNUE_OUT_DIM];   /* out_w again, for the byte dot product */
#endif
} NNUE_Weights;

static NNUE_Weights *g_weights = NULL;
static int g_out_needs_exact = 0;   /* 1 if max |out_w| > NNUE_FAST_OUT_W_LIMIT */
static uint32_t g_nnue_cache_gen = 1;
int nnue_loaded = 0;

void nnue_clear_caches(void) {
    __atomic_add_fetch(&g_nnue_cache_gen, 1u, __ATOMIC_SEQ_CST);
}

extern const unsigned char gEmbeddedNetData[];
extern const unsigned int gEmbeddedNetSize;

static uint16_t s_piece_offset[COLOR_NB][16] = {
    [WHITE] = {
        [wP] = 0,   [wN] = 64,  [wB] = 128, [wR] = 192, [wQ] = 256, [wK] = 320,
        [bP] = 384, [bN] = 448, [bB] = 512, [bR] = 576, [bQ] = 640, [bK] = 704
    },
    [BLACK] = {
        [wP] = 384, [wN] = 448, [wB] = 512, [wR] = 576, [wQ] = 640, [wK] = 704,
        [bP] = 0,   [bN] = 64,  [bB] = 128, [bR] = 192, [bQ] = 256, [bK] = 320
    }
};

static void nnue_init_piece_offset(void) {
    for (int p = 0; p < 16; p++) {
        if (p == EMPTY || TYPE_OF(p) < PAWN || TYPE_OF(p) > KING) {
            s_piece_offset[WHITE][p] = 0;
            s_piece_offset[BLACK][p] = 0;
            continue;
        }
        int c = COLOR_OF(p);
        int pt = PTYPE_OF(p);
        s_piece_offset[WHITE][p] = (uint16_t)(c * 384 + pt * 64);
        s_piece_offset[BLACK][p] = (uint16_t)((c ^ 1) * 384 + pt * 64);
    }
}

/* ── Feature Index Calculation ───────────────────────────────────────────── */
static inline void nnue_king_state(const S_BOARD *pos, int us, uint8_t *out_flip, uint8_t *out_bucket) {
    int ksq = pos->kingSq[us];
    if (ksq >= NO_SQ) {
        *out_flip = 0;
        *out_bucket = 0;
        return;
    }
    *out_flip = nnue_sq_flip(ksq);
    *out_bucket = nnue_sq_bucket(us, ksq);
}

static inline size_t nnue_feature_index(int us, int piece, int sq, int flip, int bucket) {
    int s = ((us == WHITE) ? sq : (sq ^ 56)) ^ flip;
    return (size_t)bucket * NNUE_INPUT_SIZE + (size_t)(s_piece_offset[us][piece] + s);
}

static inline const int16_t *nnue_ft_row(int us, int piece, int sq, int flip, int bucket) {
    return g_weights->ft_w + nnue_feature_index(us, piece, sq, flip, bucket) * (size_t)NNUE_HIDDEN_SIZE;
}

/* Shared integer tail of the forward pass (identical for every kernel). */
static inline int32_t nnue_finish(int32_t sum, int bucket) {
    int32_t eval = sum / NNUE_QA;
    eval += g_weights->out_b[bucket];
    eval *= NNUE_SCALE;
    eval /= (NNUE_QA * NNUE_QB);
    return eval;
}

/* ═══ Kernels ═══════════════════════════════════════════════════════════════
 * Only two accumulator kernels are needed:
 *   acc_1add_1sub : quiet moves, the hottest path.
 *   acc_apply     : dst = src + sum(adds) - sum(subs), register-tiled, so the
 *                   accumulator is loaded and stored once per tile no matter
 *                   how many rows are applied. Used for refreshes (src = bias,
 *                   adds = every piece), captures, promotions and castling.
 * dst may equal src in acc_apply.
 * ═════════════════════════════════════════════════════════════════════════ */

/* ── AVX-512BW ───────────────────────────────────────────────────────────── */
#if defined(NNUE_USE_AVX512)
#define NNUE_TILE_REGS_512 16   /* 16 zmm x 32 lanes = 512 int16 per tile */

NNUE_AVX512_FN
static inline void nnue_acc_apply_avx512(int16_t *dst, const int16_t *src,
                                         const int16_t *const *adds, int n_add,
                                         const int16_t *const *subs, int n_sub) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 32 * NNUE_TILE_REGS_512) {
        __m512i r[NNUE_TILE_REGS_512];
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++)
            r[k] = _mm512_loadu_si512((const void *)(src + base + 32 * k));
        for (int a = 0; a < n_add; a++) {
            const int16_t *row = adds[a] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_512; k++)
                r[k] = _mm512_add_epi16(r[k], _mm512_loadu_si512((const void *)(row + 32 * k)));
        }
        for (int s = 0; s < n_sub; s++) {
            const int16_t *row = subs[s] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_512; k++)
                r[k] = _mm512_sub_epi16(r[k], _mm512_loadu_si512((const void *)(row + 32 * k)));
        }
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++)
            _mm512_storeu_si512((void *)(dst + base + 32 * k), r[k]);
    }
}

NNUE_AVX512_FN
static inline void nnue_acc_apply_finny_avx512(int16_t *NNUE_RESTRICT dst,
                                               int16_t *NNUE_RESTRICT cache,
                                               const int16_t *const *adds, int n_add,
                                               const int16_t *const *subs, int n_sub) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 32 * NNUE_TILE_REGS_512) {
        __m512i r[NNUE_TILE_REGS_512];
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++)
            r[k] = _mm512_load_si512((const void *)(cache + base + 32 * k));
        for (int a = 0; a < n_add; a++) {
            const int16_t *row = adds[a] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_512; k++)
                r[k] = _mm512_add_epi16(r[k], _mm512_load_si512((const void *)(row + 32 * k)));
        }
        for (int s = 0; s < n_sub; s++) {
            const int16_t *row = subs[s] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_512; k++)
                r[k] = _mm512_sub_epi16(r[k], _mm512_load_si512((const void *)(row + 32 * k)));
        }
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++) {
            _mm512_store_si512((void *)(cache + base + 32 * k), r[k]);
            _mm512_store_si512((void *)(dst + base + 32 * k), r[k]);
        }
    }
}

NNUE_AVX512_FN
static inline void nnue_acc_1add_1sub_avx512(int16_t *NNUE_RESTRICT curr,
                                             const int16_t *NNUE_RESTRICT prev,
                                             const int16_t *NNUE_RESTRICT row_add,
                                             const int16_t *NNUE_RESTRICT row_sub) {
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        __m512i vp = _mm512_load_si512((const void *)(prev + i));
        __m512i va = _mm512_load_si512((const void *)(row_add + i));
        __m512i vs = _mm512_load_si512((const void *)(row_sub + i));
        _mm512_store_si512((void *)(curr + i), _mm512_sub_epi16(_mm512_add_epi16(vp, va), vs));
    }
}

NNUE_AVX512_FN
static inline void nnue_acc_1add_2sub_avx512(int16_t *NNUE_RESTRICT curr,
                                             const int16_t *NNUE_RESTRICT prev,
                                             const int16_t *NNUE_RESTRICT row_add,
                                             const int16_t *NNUE_RESTRICT row_sub0,
                                             const int16_t *NNUE_RESTRICT row_sub1) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 32 * NNUE_TILE_REGS_512) {
        __m512i r[NNUE_TILE_REGS_512];
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++)
            r[k] = _mm512_load_si512((const void *)(prev + base + 32 * k));
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++)
            r[k] = _mm512_add_epi16(r[k], _mm512_load_si512((const void *)(row_add + base + 32 * k)));
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++)
            r[k] = _mm512_sub_epi16(r[k], _mm512_load_si512((const void *)(row_sub0 + base + 32 * k)));
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++)
            r[k] = _mm512_sub_epi16(r[k], _mm512_load_si512((const void *)(row_sub1 + base + 32 * k)));
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_512; k++)
            _mm512_store_si512((void *)(curr + base + 32 * k), r[k]);
    }
}

#if NNUE_PAIRWISE
NNUE_AVX512_FN
static inline int32_t nnue_acc_1add_1sub_forward_avx512(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    const __m512i zero = _mm512_setzero_si512();
    const __m512i qa = _mm512_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    __m512i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 64) {
        __m512i l0 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + i)),
                                                       _mm512_load_si512((const void *)(add_us + i))),
                                      _mm512_load_si512((const void *)(sub_us + i)));
        __m512i l1 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + i + 32)),
                                                       _mm512_load_si512((const void *)(add_us + i + 32))),
                                      _mm512_load_si512((const void *)(sub_us + i + 32)));
        __m512i h0 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + NNUE_HALF_HIDDEN + i)),
                                                       _mm512_load_si512((const void *)(add_us + NNUE_HALF_HIDDEN + i))),
                                      _mm512_load_si512((const void *)(sub_us + NNUE_HALF_HIDDEN + i)));
        __m512i h1 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + NNUE_HALF_HIDDEN + i + 32)),
                                                       _mm512_load_si512((const void *)(add_us + NNUE_HALF_HIDDEN + i + 32))),
                                      _mm512_load_si512((const void *)(sub_us + NNUE_HALF_HIDDEN + i + 32)));
        _mm512_store_si512((void *)(curr_us + i), l0);
        _mm512_store_si512((void *)(curr_us + i + 32), l1);
        _mm512_store_si512((void *)(curr_us + NNUE_HALF_HIDDEN + i), h0);
        _mm512_store_si512((void *)(curr_us + NNUE_HALF_HIDDEN + i + 32), h1);
        l0 = _mm512_min_epi16(_mm512_max_epi16(l0, zero), qa);
        l1 = _mm512_min_epi16(_mm512_max_epi16(l1, zero), qa);
        h0 = _mm512_min_epi16(_mm512_max_epi16(h0, zero), qa);
        h1 = _mm512_min_epi16(_mm512_max_epi16(h1, zero), qa);
        sum0 = _mm512_add_epi32(sum0, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_us + i)), l0), h0));
        sum1 = _mm512_add_epi32(sum1, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_us + i + 32)), l1), h1));
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 64) {
        __m512i l0 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + i)),
                                                       _mm512_load_si512((const void *)(add_them + i))),
                                      _mm512_load_si512((const void *)(sub_them + i)));
        __m512i l1 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + i + 32)),
                                                       _mm512_load_si512((const void *)(add_them + i + 32))),
                                      _mm512_load_si512((const void *)(sub_them + i + 32)));
        __m512i h0 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + NNUE_HALF_HIDDEN + i)),
                                                       _mm512_load_si512((const void *)(add_them + NNUE_HALF_HIDDEN + i))),
                                      _mm512_load_si512((const void *)(sub_them + NNUE_HALF_HIDDEN + i)));
        __m512i h1 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + NNUE_HALF_HIDDEN + i + 32)),
                                                       _mm512_load_si512((const void *)(add_them + NNUE_HALF_HIDDEN + i + 32))),
                                      _mm512_load_si512((const void *)(sub_them + NNUE_HALF_HIDDEN + i + 32)));
        _mm512_store_si512((void *)(curr_them + i), l0);
        _mm512_store_si512((void *)(curr_them + i + 32), l1);
        _mm512_store_si512((void *)(curr_them + NNUE_HALF_HIDDEN + i), h0);
        _mm512_store_si512((void *)(curr_them + NNUE_HALF_HIDDEN + i + 32), h1);
        l0 = _mm512_min_epi16(_mm512_max_epi16(l0, zero), qa);
        l1 = _mm512_min_epi16(_mm512_max_epi16(l1, zero), qa);
        h0 = _mm512_min_epi16(_mm512_max_epi16(h0, zero), qa);
        h1 = _mm512_min_epi16(_mm512_max_epi16(h1, zero), qa);
        sum2 = _mm512_add_epi32(sum2, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_them + i)), l0), h0));
        sum3 = _mm512_add_epi32(sum3, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_them + i + 32)), l1), h1));
    }
    __m512i total = _mm512_add_epi32(_mm512_add_epi32(sum0, sum1),
                                     _mm512_add_epi32(sum2, sum3));
    return nnue_finish(_mm512_reduce_add_epi32(total), bucket);
}

NNUE_AVX512_FN
static inline int32_t nnue_acc_1add_2sub_forward_avx512(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    const __m512i zero = _mm512_setzero_si512();
    const __m512i qa = _mm512_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    __m512i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 64) {
        __m512i l0 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + i)),
                                                                        _mm512_load_si512((const void *)(add_us + i))),
                                                       _mm512_load_si512((const void *)(sub0_us + i))),
                                      _mm512_load_si512((const void *)(sub1_us + i)));
        __m512i l1 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + i + 32)),
                                                                        _mm512_load_si512((const void *)(add_us + i + 32))),
                                                       _mm512_load_si512((const void *)(sub0_us + i + 32))),
                                      _mm512_load_si512((const void *)(sub1_us + i + 32)));
        __m512i h0 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + NNUE_HALF_HIDDEN + i)),
                                                                        _mm512_load_si512((const void *)(add_us + NNUE_HALF_HIDDEN + i))),
                                                       _mm512_load_si512((const void *)(sub0_us + NNUE_HALF_HIDDEN + i))),
                                      _mm512_load_si512((const void *)(sub1_us + NNUE_HALF_HIDDEN + i)));
        __m512i h1 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + NNUE_HALF_HIDDEN + i + 32)),
                                                                        _mm512_load_si512((const void *)(add_us + NNUE_HALF_HIDDEN + i + 32))),
                                                       _mm512_load_si512((const void *)(sub0_us + NNUE_HALF_HIDDEN + i + 32))),
                                      _mm512_load_si512((const void *)(sub1_us + NNUE_HALF_HIDDEN + i + 32)));
        _mm512_store_si512((void *)(curr_us + i), l0);
        _mm512_store_si512((void *)(curr_us + i + 32), l1);
        _mm512_store_si512((void *)(curr_us + NNUE_HALF_HIDDEN + i), h0);
        _mm512_store_si512((void *)(curr_us + NNUE_HALF_HIDDEN + i + 32), h1);
        l0 = _mm512_min_epi16(_mm512_max_epi16(l0, zero), qa);
        l1 = _mm512_min_epi16(_mm512_max_epi16(l1, zero), qa);
        h0 = _mm512_min_epi16(_mm512_max_epi16(h0, zero), qa);
        h1 = _mm512_min_epi16(_mm512_max_epi16(h1, zero), qa);
        sum0 = _mm512_add_epi32(sum0, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_us + i)), l0), h0));
        sum1 = _mm512_add_epi32(sum1, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_us + i + 32)), l1), h1));
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 64) {
        __m512i l0 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + i)),
                                                                        _mm512_load_si512((const void *)(add_them + i))),
                                                       _mm512_load_si512((const void *)(sub0_them + i))),
                                      _mm512_load_si512((const void *)(sub1_them + i)));
        __m512i l1 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + i + 32)),
                                                                        _mm512_load_si512((const void *)(add_them + i + 32))),
                                                       _mm512_load_si512((const void *)(sub0_them + i + 32))),
                                      _mm512_load_si512((const void *)(sub1_them + i + 32)));
        __m512i h0 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + NNUE_HALF_HIDDEN + i)),
                                                                        _mm512_load_si512((const void *)(add_them + NNUE_HALF_HIDDEN + i))),
                                                       _mm512_load_si512((const void *)(sub0_them + NNUE_HALF_HIDDEN + i))),
                                      _mm512_load_si512((const void *)(sub1_them + NNUE_HALF_HIDDEN + i)));
        __m512i h1 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + NNUE_HALF_HIDDEN + i + 32)),
                                                                        _mm512_load_si512((const void *)(add_them + NNUE_HALF_HIDDEN + i + 32))),
                                                       _mm512_load_si512((const void *)(sub0_them + NNUE_HALF_HIDDEN + i + 32))),
                                      _mm512_load_si512((const void *)(sub1_them + NNUE_HALF_HIDDEN + i + 32)));
        _mm512_store_si512((void *)(curr_them + i), l0);
        _mm512_store_si512((void *)(curr_them + i + 32), l1);
        _mm512_store_si512((void *)(curr_them + NNUE_HALF_HIDDEN + i), h0);
        _mm512_store_si512((void *)(curr_them + NNUE_HALF_HIDDEN + i + 32), h1);
        l0 = _mm512_min_epi16(_mm512_max_epi16(l0, zero), qa);
        l1 = _mm512_min_epi16(_mm512_max_epi16(l1, zero), qa);
        h0 = _mm512_min_epi16(_mm512_max_epi16(h0, zero), qa);
        h1 = _mm512_min_epi16(_mm512_max_epi16(h1, zero), qa);
        sum2 = _mm512_add_epi32(sum2, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_them + i)), l0), h0));
        sum3 = _mm512_add_epi32(sum3, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_them + i + 32)), l1), h1));
    }
    __m512i total = _mm512_add_epi32(_mm512_add_epi32(sum0, sum1),
                                     _mm512_add_epi32(sum2, sum3));
    return nnue_finish(_mm512_reduce_add_epi32(total), bucket);
}

NNUE_AVX512_FN
static inline int32_t nnue_forward_avx512(const int16_t *NNUE_RESTRICT us,
                                          const int16_t *NNUE_RESTRICT them, int bucket) {
    const __m512i zero = _mm512_setzero_si512();
    const __m512i qa = _mm512_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    __m512i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 64) {
        __m512i ul0 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(us + i)), zero), qa);
        __m512i ul1 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(us + i + 32)), zero), qa);
        __m512i uh0 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(us + NNUE_HALF_HIDDEN + i)), zero), qa);
        __m512i uh1 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(us + NNUE_HALF_HIDDEN + i + 32)), zero), qa);

        __m512i tl0 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(them + i)), zero), qa);
        __m512i tl1 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(them + i + 32)), zero), qa);
        __m512i th0 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(them + NNUE_HALF_HIDDEN + i)), zero), qa);
        __m512i th1 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(them + NNUE_HALF_HIDDEN + i + 32)), zero), qa);

        __m512i wu0 = _mm512_load_si512((const void *)(w_us + i));
        __m512i wu1 = _mm512_load_si512((const void *)(w_us + i + 32));
        __m512i wt0 = _mm512_load_si512((const void *)(w_them + i));
        __m512i wt1 = _mm512_load_si512((const void *)(w_them + i + 32));

        sum0 = _mm512_add_epi32(sum0, _mm512_madd_epi16(_mm512_mullo_epi16(wu0, ul0), uh0));
        sum1 = _mm512_add_epi32(sum1, _mm512_madd_epi16(_mm512_mullo_epi16(wu1, ul1), uh1));
        sum2 = _mm512_add_epi32(sum2, _mm512_madd_epi16(_mm512_mullo_epi16(wt0, tl0), th0));
        sum3 = _mm512_add_epi32(sum3, _mm512_madd_epi16(_mm512_mullo_epi16(wt1, tl1), th1));
    }
    __m512i total = _mm512_add_epi32(_mm512_add_epi32(sum0, sum1),
                                     _mm512_add_epi32(sum2, sum3));
    return nnue_finish(_mm512_reduce_add_epi32(total), bucket);
}

NNUE_AVX512_FN
static inline int32_t nnue_forward_exact_avx512(const int16_t *us, const int16_t *them, int bucket) {
    const __m512i zero = _mm512_setzero_si512();
    const __m512i qa = _mm512_set1_epi16(NNUE_QA);
    const int16_t *acc[2] = { us, them };
    __m512i sum = zero;
    for (int side = 0; side < 2; side++) {
        const int16_t *a = acc[side];
        const int16_t *w = g_weights->out_w[bucket] + side * NNUE_HALF_HIDDEN;
        for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
            __m512i cl = _mm512_min_epi16(_mm512_max_epi16(_mm512_loadu_si512((const void *)(a + i)), zero), qa);
            __m512i ch = _mm512_min_epi16(_mm512_max_epi16(_mm512_loadu_si512((const void *)(a + NNUE_HALF_HIDDEN + i)), zero), qa);
            __m512i sq = _mm512_mullo_epi16(cl, ch);
            __m512i wv = _mm512_loadu_si512((const void *)(w + i));
            __m512i ws = _mm512_srai_epi16(wv, 15);
            sum = _mm512_add_epi32(sum, _mm512_mullo_epi32(_mm512_unpacklo_epi16(sq, zero),
                                                           _mm512_unpacklo_epi16(wv, ws)));
            sum = _mm512_add_epi32(sum, _mm512_mullo_epi32(_mm512_unpackhi_epi16(sq, zero),
                                                           _mm512_unpackhi_epi16(wv, ws)));
        }
    }
    return nnue_finish(_mm512_reduce_add_epi32(sum), bucket);
}
#else
NNUE_AVX512_FN
static inline int32_t nnue_acc_1add_1sub_forward_avx512(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    const __m512i zero = _mm512_setzero_si512();
    const __m512i qa = _mm512_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    __m512i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m512i v0 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + i)),
                                                       _mm512_load_si512((const void *)(add_us + i))),
                                      _mm512_load_si512((const void *)(sub_us + i)));
        __m512i v1 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + i + 32)),
                                                       _mm512_load_si512((const void *)(add_us + i + 32))),
                                      _mm512_load_si512((const void *)(sub_us + i + 32)));
        _mm512_store_si512((void *)(curr_us + i), v0);
        _mm512_store_si512((void *)(curr_us + i + 32), v1);
        v0 = _mm512_min_epi16(_mm512_max_epi16(v0, zero), qa);
        v1 = _mm512_min_epi16(_mm512_max_epi16(v1, zero), qa);
        sum0 = _mm512_add_epi32(sum0, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_us + i)), v0), v0));
        sum1 = _mm512_add_epi32(sum1, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_us + i + 32)), v1), v1));
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m512i v0 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + i)),
                                                       _mm512_load_si512((const void *)(add_them + i))),
                                      _mm512_load_si512((const void *)(sub_them + i)));
        __m512i v1 = _mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + i + 32)),
                                                       _mm512_load_si512((const void *)(add_them + i + 32))),
                                      _mm512_load_si512((const void *)(sub_them + i + 32)));
        _mm512_store_si512((void *)(curr_them + i), v0);
        _mm512_store_si512((void *)(curr_them + i + 32), v1);
        v0 = _mm512_min_epi16(_mm512_max_epi16(v0, zero), qa);
        v1 = _mm512_min_epi16(_mm512_max_epi16(v1, zero), qa);
        sum2 = _mm512_add_epi32(sum2, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_them + i)), v0), v0));
        sum3 = _mm512_add_epi32(sum3, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_them + i + 32)), v1), v1));
    }
    __m512i total = _mm512_add_epi32(_mm512_add_epi32(sum0, sum1),
                                     _mm512_add_epi32(sum2, sum3));
    return nnue_finish(_mm512_reduce_add_epi32(total), bucket);
}

NNUE_AVX512_FN
static inline int32_t nnue_acc_1add_2sub_forward_avx512(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    const __m512i zero = _mm512_setzero_si512();
    const __m512i qa = _mm512_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    __m512i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m512i v0 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + i)),
                                                                        _mm512_load_si512((const void *)(add_us + i))),
                                                       _mm512_load_si512((const void *)(sub0_us + i))),
                                      _mm512_load_si512((const void *)(sub1_us + i)));
        __m512i v1 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_us + i + 32)),
                                                                        _mm512_load_si512((const void *)(add_us + i + 32))),
                                                       _mm512_load_si512((const void *)(sub0_us + i + 32))),
                                      _mm512_load_si512((const void *)(sub1_us + i + 32)));
        _mm512_store_si512((void *)(curr_us + i), v0);
        _mm512_store_si512((void *)(curr_us + i + 32), v1);
        v0 = _mm512_min_epi16(_mm512_max_epi16(v0, zero), qa);
        v1 = _mm512_min_epi16(_mm512_max_epi16(v1, zero), qa);
        sum0 = _mm512_add_epi32(sum0, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_us + i)), v0), v0));
        sum1 = _mm512_add_epi32(sum1, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_us + i + 32)), v1), v1));
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m512i v0 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + i)),
                                                                        _mm512_load_si512((const void *)(add_them + i))),
                                                       _mm512_load_si512((const void *)(sub0_them + i))),
                                      _mm512_load_si512((const void *)(sub1_them + i)));
        __m512i v1 = _mm512_sub_epi16(_mm512_sub_epi16(_mm512_add_epi16(_mm512_load_si512((const void *)(prev_them + i + 32)),
                                                                        _mm512_load_si512((const void *)(add_them + i + 32))),
                                                       _mm512_load_si512((const void *)(sub0_them + i + 32))),
                                      _mm512_load_si512((const void *)(sub1_them + i + 32)));
        _mm512_store_si512((void *)(curr_them + i), v0);
        _mm512_store_si512((void *)(curr_them + i + 32), v1);
        v0 = _mm512_min_epi16(_mm512_max_epi16(v0, zero), qa);
        v1 = _mm512_min_epi16(_mm512_max_epi16(v1, zero), qa);
        sum2 = _mm512_add_epi32(sum2, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_them + i)), v0), v0));
        sum3 = _mm512_add_epi32(sum3, _mm512_madd_epi16(_mm512_mullo_epi16(_mm512_load_si512((const void *)(w_them + i + 32)), v1), v1));
    }
    __m512i total = _mm512_add_epi32(_mm512_add_epi32(sum0, sum1),
                                     _mm512_add_epi32(sum2, sum3));
    return nnue_finish(_mm512_reduce_add_epi32(total), bucket);
}

NNUE_AVX512_FN
static inline int32_t nnue_forward_avx512(const int16_t *NNUE_RESTRICT us,
                                          const int16_t *NNUE_RESTRICT them, int bucket) {
    const __m512i zero = _mm512_setzero_si512();
    const __m512i qa = _mm512_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    __m512i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m512i u0 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(us + i)), zero), qa);
        __m512i u1 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(us + i + 32)), zero), qa);
        __m512i t0 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(them + i)), zero), qa);
        __m512i t1 = _mm512_min_epi16(_mm512_max_epi16(_mm512_load_si512((const void *)(them + i + 32)), zero), qa);

        __m512i wu0 = _mm512_load_si512((const void *)(w_us + i));
        __m512i wu1 = _mm512_load_si512((const void *)(w_us + i + 32));
        __m512i wt0 = _mm512_load_si512((const void *)(w_them + i));
        __m512i wt1 = _mm512_load_si512((const void *)(w_them + i + 32));

        sum0 = _mm512_add_epi32(sum0, _mm512_madd_epi16(_mm512_mullo_epi16(wu0, u0), u0));
        sum1 = _mm512_add_epi32(sum1, _mm512_madd_epi16(_mm512_mullo_epi16(wu1, u1), u1));
        sum2 = _mm512_add_epi32(sum2, _mm512_madd_epi16(_mm512_mullo_epi16(wt0, t0), t0));
        sum3 = _mm512_add_epi32(sum3, _mm512_madd_epi16(_mm512_mullo_epi16(wt1, t1), t1));
    }
    __m512i total = _mm512_add_epi32(_mm512_add_epi32(sum0, sum1),
                                     _mm512_add_epi32(sum2, sum3));
    return nnue_finish(_mm512_reduce_add_epi32(total), bucket);
}

/* Exact variant for nets with |out_w| > 128: v^2 (<= 65025) is widened to
 * 32 bits and multiplied by the sign-extended weight. */
NNUE_AVX512_FN
static inline int32_t nnue_forward_exact_avx512(const int16_t *us, const int16_t *them, int bucket) {
    const __m512i zero = _mm512_setzero_si512();
    const __m512i qa = _mm512_set1_epi16(NNUE_QA);
    const int16_t *acc[2] = { us, them };
    __m512i sum = zero;
    for (int side = 0; side < 2; side++) {
        const int16_t *a = acc[side];
        const int16_t *w = g_weights->out_w[bucket] + side * NNUE_HIDDEN_SIZE;
        for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
            __m512i c = _mm512_min_epi16(_mm512_max_epi16(_mm512_loadu_si512((const void *)(a + i)), zero), qa);
            __m512i sq = _mm512_mullo_epi16(c, c);
            __m512i wv = _mm512_loadu_si512((const void *)(w + i));
            __m512i ws = _mm512_srai_epi16(wv, 15);
            sum = _mm512_add_epi32(sum, _mm512_mullo_epi32(_mm512_unpacklo_epi16(sq, zero),
                                                           _mm512_unpacklo_epi16(wv, ws)));
            sum = _mm512_add_epi32(sum, _mm512_mullo_epi32(_mm512_unpackhi_epi16(sq, zero),
                                                           _mm512_unpackhi_epi16(wv, ws)));
        }
    }
    return nnue_finish(_mm512_reduce_add_epi32(sum), bucket);
}
#endif /* NNUE_PAIRWISE */
#endif /* NNUE_USE_AVX512 */

/* ── AVX2 ────────────────────────────────────────────────────────────────── */
#if defined(NNUE_HAVE_AVX2_DISPATCH)
#define NNUE_TILE_REGS_256 8    /* 8 ymm x 16 lanes = 128 int16 per tile */

NNUE_AVX2_FN
static inline void nnue_acc_apply_avx2(int16_t *dst, const int16_t *src,
                                       const int16_t *const *adds, int n_add,
                                       const int16_t *const *subs, int n_sub) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 16 * NNUE_TILE_REGS_256) {
        __m256i r[NNUE_TILE_REGS_256];
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_256; k++)
            r[k] = _mm256_load_si256((const __m256i *)(src + base + 16 * k));
        for (int a = 0; a < n_add; a++) {
            const int16_t *row = adds[a] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_256; k++)
                r[k] = _mm256_add_epi16(r[k], _mm256_load_si256((const __m256i *)(row + 16 * k)));
        }
        for (int s = 0; s < n_sub; s++) {
            const int16_t *row = subs[s] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_256; k++)
                r[k] = _mm256_sub_epi16(r[k], _mm256_load_si256((const __m256i *)(row + 16 * k)));
        }
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_256; k++)
            _mm256_store_si256((__m256i *)(dst + base + 16 * k), r[k]);
    }
}

NNUE_AVX2_FN
static inline void nnue_acc_apply_finny_avx2(int16_t *NNUE_RESTRICT dst,
                                             int16_t *NNUE_RESTRICT cache,
                                             const int16_t *const *adds, int n_add,
                                             const int16_t *const *subs, int n_sub) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 16 * NNUE_TILE_REGS_256) {
        __m256i r[NNUE_TILE_REGS_256];
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_256; k++)
            r[k] = _mm256_load_si256((const __m256i *)(cache + base + 16 * k));
        for (int a = 0; a < n_add; a++) {
            const int16_t *row = adds[a] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_256; k++)
                r[k] = _mm256_add_epi16(r[k], _mm256_load_si256((const __m256i *)(row + 16 * k)));
        }
        for (int s = 0; s < n_sub; s++) {
            const int16_t *row = subs[s] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_256; k++)
                r[k] = _mm256_sub_epi16(r[k], _mm256_load_si256((const __m256i *)(row + 16 * k)));
        }
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_256; k++) {
            _mm256_store_si256((__m256i *)(cache + base + 16 * k), r[k]);
            _mm256_store_si256((__m256i *)(dst + base + 16 * k), r[k]);
        }
    }
}

NNUE_AVX2_FN
static inline void nnue_acc_1add_1sub_avx2(int16_t *NNUE_RESTRICT curr,
                                           const int16_t *NNUE_RESTRICT prev,
                                           const int16_t *NNUE_RESTRICT row_add,
                                           const int16_t *NNUE_RESTRICT row_sub) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 128) {
        __m256i r0 = _mm256_load_si256((const __m256i *)(prev + base + 0));
        __m256i r1 = _mm256_load_si256((const __m256i *)(prev + base + 16));
        __m256i r2 = _mm256_load_si256((const __m256i *)(prev + base + 32));
        __m256i r3 = _mm256_load_si256((const __m256i *)(prev + base + 48));
        __m256i r4 = _mm256_load_si256((const __m256i *)(prev + base + 64));
        __m256i r5 = _mm256_load_si256((const __m256i *)(prev + base + 80));
        __m256i r6 = _mm256_load_si256((const __m256i *)(prev + base + 96));
        __m256i r7 = _mm256_load_si256((const __m256i *)(prev + base + 112));

        r0 = _mm256_add_epi16(r0, _mm256_load_si256((const __m256i *)(row_add + base + 0)));
        r1 = _mm256_add_epi16(r1, _mm256_load_si256((const __m256i *)(row_add + base + 16)));
        r2 = _mm256_add_epi16(r2, _mm256_load_si256((const __m256i *)(row_add + base + 32)));
        r3 = _mm256_add_epi16(r3, _mm256_load_si256((const __m256i *)(row_add + base + 48)));
        r4 = _mm256_add_epi16(r4, _mm256_load_si256((const __m256i *)(row_add + base + 64)));
        r5 = _mm256_add_epi16(r5, _mm256_load_si256((const __m256i *)(row_add + base + 80)));
        r6 = _mm256_add_epi16(r6, _mm256_load_si256((const __m256i *)(row_add + base + 96)));
        r7 = _mm256_add_epi16(r7, _mm256_load_si256((const __m256i *)(row_add + base + 112)));

        r0 = _mm256_sub_epi16(r0, _mm256_load_si256((const __m256i *)(row_sub + base + 0)));
        r1 = _mm256_sub_epi16(r1, _mm256_load_si256((const __m256i *)(row_sub + base + 16)));
        r2 = _mm256_sub_epi16(r2, _mm256_load_si256((const __m256i *)(row_sub + base + 32)));
        r3 = _mm256_sub_epi16(r3, _mm256_load_si256((const __m256i *)(row_sub + base + 48)));
        r4 = _mm256_sub_epi16(r4, _mm256_load_si256((const __m256i *)(row_sub + base + 64)));
        r5 = _mm256_sub_epi16(r5, _mm256_load_si256((const __m256i *)(row_sub + base + 80)));
        r6 = _mm256_sub_epi16(r6, _mm256_load_si256((const __m256i *)(row_sub + base + 96)));
        r7 = _mm256_sub_epi16(r7, _mm256_load_si256((const __m256i *)(row_sub + base + 112)));

        _mm256_store_si256((__m256i *)(curr + base + 0), r0);
        _mm256_store_si256((__m256i *)(curr + base + 16), r1);
        _mm256_store_si256((__m256i *)(curr + base + 32), r2);
        _mm256_store_si256((__m256i *)(curr + base + 48), r3);
        _mm256_store_si256((__m256i *)(curr + base + 64), r4);
        _mm256_store_si256((__m256i *)(curr + base + 80), r5);
        _mm256_store_si256((__m256i *)(curr + base + 96), r6);
        _mm256_store_si256((__m256i *)(curr + base + 112), r7);
    }
}

NNUE_AVX2_FN
static inline void nnue_acc_1add_2sub_avx2(int16_t *NNUE_RESTRICT curr,
                                           const int16_t *NNUE_RESTRICT prev,
                                           const int16_t *NNUE_RESTRICT row_add,
                                           const int16_t *NNUE_RESTRICT row_sub0,
                                           const int16_t *NNUE_RESTRICT row_sub1) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 128) {
        __m256i r0 = _mm256_load_si256((const __m256i *)(prev + base + 0));
        __m256i r1 = _mm256_load_si256((const __m256i *)(prev + base + 16));
        __m256i r2 = _mm256_load_si256((const __m256i *)(prev + base + 32));
        __m256i r3 = _mm256_load_si256((const __m256i *)(prev + base + 48));
        __m256i r4 = _mm256_load_si256((const __m256i *)(prev + base + 64));
        __m256i r5 = _mm256_load_si256((const __m256i *)(prev + base + 80));
        __m256i r6 = _mm256_load_si256((const __m256i *)(prev + base + 96));
        __m256i r7 = _mm256_load_si256((const __m256i *)(prev + base + 112));

        r0 = _mm256_add_epi16(r0, _mm256_load_si256((const __m256i *)(row_add + base + 0)));
        r1 = _mm256_add_epi16(r1, _mm256_load_si256((const __m256i *)(row_add + base + 16)));
        r2 = _mm256_add_epi16(r2, _mm256_load_si256((const __m256i *)(row_add + base + 32)));
        r3 = _mm256_add_epi16(r3, _mm256_load_si256((const __m256i *)(row_add + base + 48)));
        r4 = _mm256_add_epi16(r4, _mm256_load_si256((const __m256i *)(row_add + base + 64)));
        r5 = _mm256_add_epi16(r5, _mm256_load_si256((const __m256i *)(row_add + base + 80)));
        r6 = _mm256_add_epi16(r6, _mm256_load_si256((const __m256i *)(row_add + base + 96)));
        r7 = _mm256_add_epi16(r7, _mm256_load_si256((const __m256i *)(row_add + base + 112)));

        r0 = _mm256_sub_epi16(r0, _mm256_load_si256((const __m256i *)(row_sub0 + base + 0)));
        r1 = _mm256_sub_epi16(r1, _mm256_load_si256((const __m256i *)(row_sub0 + base + 16)));
        r2 = _mm256_sub_epi16(r2, _mm256_load_si256((const __m256i *)(row_sub0 + base + 32)));
        r3 = _mm256_sub_epi16(r3, _mm256_load_si256((const __m256i *)(row_sub0 + base + 48)));
        r4 = _mm256_sub_epi16(r4, _mm256_load_si256((const __m256i *)(row_sub0 + base + 64)));
        r5 = _mm256_sub_epi16(r5, _mm256_load_si256((const __m256i *)(row_sub0 + base + 80)));
        r6 = _mm256_sub_epi16(r6, _mm256_load_si256((const __m256i *)(row_sub0 + base + 96)));
        r7 = _mm256_sub_epi16(r7, _mm256_load_si256((const __m256i *)(row_sub0 + base + 112)));

        r0 = _mm256_sub_epi16(r0, _mm256_load_si256((const __m256i *)(row_sub1 + base + 0)));
        r1 = _mm256_sub_epi16(r1, _mm256_load_si256((const __m256i *)(row_sub1 + base + 16)));
        r2 = _mm256_sub_epi16(r2, _mm256_load_si256((const __m256i *)(row_sub1 + base + 32)));
        r3 = _mm256_sub_epi16(r3, _mm256_load_si256((const __m256i *)(row_sub1 + base + 48)));
        r4 = _mm256_sub_epi16(r4, _mm256_load_si256((const __m256i *)(row_sub1 + base + 64)));
        r5 = _mm256_sub_epi16(r5, _mm256_load_si256((const __m256i *)(row_sub1 + base + 80)));
        r6 = _mm256_sub_epi16(r6, _mm256_load_si256((const __m256i *)(row_sub1 + base + 96)));
        r7 = _mm256_sub_epi16(r7, _mm256_load_si256((const __m256i *)(row_sub1 + base + 112)));

        _mm256_store_si256((__m256i *)(curr + base + 0), r0);
        _mm256_store_si256((__m256i *)(curr + base + 16), r1);
        _mm256_store_si256((__m256i *)(curr + base + 32), r2);
        _mm256_store_si256((__m256i *)(curr + base + 48), r3);
        _mm256_store_si256((__m256i *)(curr + base + 64), r4);
        _mm256_store_si256((__m256i *)(curr + base + 80), r5);
        _mm256_store_si256((__m256i *)(curr + base + 96), r6);
        _mm256_store_si256((__m256i *)(curr + base + 112), r7);
    }
}

NNUE_AVX2_FN
static inline int32_t nnue_hsum_epi32_avx2(__m256i v) {
    __m128i s = _mm_add_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, _MM_SHUFFLE(1, 0, 3, 2)));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(s);
}

#if NNUE_PAIRWISE
NNUE_AVX2_FN
static inline int32_t nnue_acc_1add_1sub_forward_avx2(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qa = _mm256_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    __m256i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        __m256i l0 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i)),
                                                       _mm256_load_si256((const __m256i *)(add_us + i))),
                                      _mm256_load_si256((const __m256i *)(sub_us + i)));
        __m256i l1 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i + 16)),
                                                       _mm256_load_si256((const __m256i *)(add_us + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub_us + i + 16)));
        __m256i h0 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + NNUE_HALF_HIDDEN + i)),
                                                       _mm256_load_si256((const __m256i *)(add_us + NNUE_HALF_HIDDEN + i))),
                                      _mm256_load_si256((const __m256i *)(sub_us + NNUE_HALF_HIDDEN + i)));
        __m256i h1 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + NNUE_HALF_HIDDEN + i + 16)),
                                                       _mm256_load_si256((const __m256i *)(add_us + NNUE_HALF_HIDDEN + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub_us + NNUE_HALF_HIDDEN + i + 16)));
        _mm256_store_si256((__m256i *)(curr_us + i), l0);
        _mm256_store_si256((__m256i *)(curr_us + i + 16), l1);
        _mm256_store_si256((__m256i *)(curr_us + NNUE_HALF_HIDDEN + i), h0);
        _mm256_store_si256((__m256i *)(curr_us + NNUE_HALF_HIDDEN + i + 16), h1);

        l0 = _mm256_min_epi16(_mm256_max_epi16(l0, zero), qa);
        l1 = _mm256_min_epi16(_mm256_max_epi16(l1, zero), qa);
        h0 = _mm256_min_epi16(_mm256_max_epi16(h0, zero), qa);
        h1 = _mm256_min_epi16(_mm256_max_epi16(h1, zero), qa);

        sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i)), l0), h0));
        sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i + 16)), l1), h1));
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        __m256i l0 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i)),
                                                       _mm256_load_si256((const __m256i *)(add_them + i))),
                                      _mm256_load_si256((const __m256i *)(sub_them + i)));
        __m256i l1 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i + 16)),
                                                       _mm256_load_si256((const __m256i *)(add_them + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub_them + i + 16)));
        __m256i h0 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + NNUE_HALF_HIDDEN + i)),
                                                       _mm256_load_si256((const __m256i *)(add_them + NNUE_HALF_HIDDEN + i))),
                                      _mm256_load_si256((const __m256i *)(sub_them + NNUE_HALF_HIDDEN + i)));
        __m256i h1 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + NNUE_HALF_HIDDEN + i + 16)),
                                                       _mm256_load_si256((const __m256i *)(add_them + NNUE_HALF_HIDDEN + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub_them + NNUE_HALF_HIDDEN + i + 16)));
        _mm256_store_si256((__m256i *)(curr_them + i), l0);
        _mm256_store_si256((__m256i *)(curr_them + i + 16), l1);
        _mm256_store_si256((__m256i *)(curr_them + NNUE_HALF_HIDDEN + i), h0);
        _mm256_store_si256((__m256i *)(curr_them + NNUE_HALF_HIDDEN + i + 16), h1);

        l0 = _mm256_min_epi16(_mm256_max_epi16(l0, zero), qa);
        l1 = _mm256_min_epi16(_mm256_max_epi16(l1, zero), qa);
        h0 = _mm256_min_epi16(_mm256_max_epi16(h0, zero), qa);
        h1 = _mm256_min_epi16(_mm256_max_epi16(h1, zero), qa);

        sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i)), l0), h0));
        sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i + 16)), l1), h1));
    }
    __m256i total = _mm256_add_epi32(_mm256_add_epi32(sum0, sum1),
                                     _mm256_add_epi32(sum2, sum3));
    return nnue_finish(nnue_hsum_epi32_avx2(total), bucket);
}

NNUE_AVX2_FN
static inline int32_t nnue_acc_1add_2sub_forward_avx2(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qa = _mm256_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    __m256i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        __m256i l0 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i)),
                                                                        _mm256_load_si256((const __m256i *)(add_us + i))),
                                                       _mm256_load_si256((const __m256i *)(sub0_us + i))),
                                      _mm256_load_si256((const __m256i *)(sub1_us + i)));
        __m256i l1 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i + 16)),
                                                                        _mm256_load_si256((const __m256i *)(add_us + i + 16))),
                                                       _mm256_load_si256((const __m256i *)(sub0_us + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub1_us + i + 16)));
        __m256i h0 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + NNUE_HALF_HIDDEN + i)),
                                                                        _mm256_load_si256((const __m256i *)(add_us + NNUE_HALF_HIDDEN + i))),
                                                       _mm256_load_si256((const __m256i *)(sub0_us + NNUE_HALF_HIDDEN + i))),
                                      _mm256_load_si256((const __m256i *)(sub1_us + NNUE_HALF_HIDDEN + i)));
        __m256i h1 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + NNUE_HALF_HIDDEN + i + 16)),
                                                                        _mm256_load_si256((const __m256i *)(add_us + NNUE_HALF_HIDDEN + i + 16))),
                                                       _mm256_load_si256((const __m256i *)(sub0_us + NNUE_HALF_HIDDEN + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub1_us + NNUE_HALF_HIDDEN + i + 16)));
        _mm256_store_si256((__m256i *)(curr_us + i), l0);
        _mm256_store_si256((__m256i *)(curr_us + i + 16), l1);
        _mm256_store_si256((__m256i *)(curr_us + NNUE_HALF_HIDDEN + i), h0);
        _mm256_store_si256((__m256i *)(curr_us + NNUE_HALF_HIDDEN + i + 16), h1);

        l0 = _mm256_min_epi16(_mm256_max_epi16(l0, zero), qa);
        l1 = _mm256_min_epi16(_mm256_max_epi16(l1, zero), qa);
        h0 = _mm256_min_epi16(_mm256_max_epi16(h0, zero), qa);
        h1 = _mm256_min_epi16(_mm256_max_epi16(h1, zero), qa);

        sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i)), l0), h0));
        sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i + 16)), l1), h1));
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        __m256i l0 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i)),
                                                                        _mm256_load_si256((const __m256i *)(add_them + i))),
                                                       _mm256_load_si256((const __m256i *)(sub0_them + i))),
                                      _mm256_load_si256((const __m256i *)(sub1_them + i)));
        __m256i l1 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i + 16)),
                                                                        _mm256_load_si256((const __m256i *)(add_them + i + 16))),
                                                       _mm256_load_si256((const __m256i *)(sub0_them + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub1_them + i + 16)));
        __m256i h0 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + NNUE_HALF_HIDDEN + i)),
                                                                        _mm256_load_si256((const __m256i *)(add_them + NNUE_HALF_HIDDEN + i))),
                                                       _mm256_load_si256((const __m256i *)(sub0_them + NNUE_HALF_HIDDEN + i))),
                                      _mm256_load_si256((const __m256i *)(sub1_them + NNUE_HALF_HIDDEN + i)));
        __m256i h1 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + NNUE_HALF_HIDDEN + i + 16)),
                                                                        _mm256_load_si256((const __m256i *)(add_them + NNUE_HALF_HIDDEN + i + 16))),
                                                       _mm256_load_si256((const __m256i *)(sub0_them + NNUE_HALF_HIDDEN + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub1_them + NNUE_HALF_HIDDEN + i + 16)));
        _mm256_store_si256((__m256i *)(curr_them + i), l0);
        _mm256_store_si256((__m256i *)(curr_them + i + 16), l1);
        _mm256_store_si256((__m256i *)(curr_them + NNUE_HALF_HIDDEN + i), h0);
        _mm256_store_si256((__m256i *)(curr_them + NNUE_HALF_HIDDEN + i + 16), h1);

        l0 = _mm256_min_epi16(_mm256_max_epi16(l0, zero), qa);
        l1 = _mm256_min_epi16(_mm256_max_epi16(l1, zero), qa);
        h0 = _mm256_min_epi16(_mm256_max_epi16(h0, zero), qa);
        h1 = _mm256_min_epi16(_mm256_max_epi16(h1, zero), qa);

        sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i)), l0), h0));
        sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i + 16)), l1), h1));
    }
    __m256i total = _mm256_add_epi32(_mm256_add_epi32(sum0, sum1),
                                     _mm256_add_epi32(sum2, sum3));
    return nnue_finish(nnue_hsum_epi32_avx2(total), bucket);
}

NNUE_AVX2_FN
static inline int32_t nnue_forward_avx2(const int16_t *NNUE_RESTRICT us,
                                        const int16_t *NNUE_RESTRICT them, int bucket) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qa = _mm256_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    __m256i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        __m256i ul0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(us + i)), zero), qa);
        __m256i ul1 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(us + i + 16)), zero), qa);
        __m256i uh0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(us + NNUE_HALF_HIDDEN + i)), zero), qa);
        __m256i uh1 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(us + NNUE_HALF_HIDDEN + i + 16)), zero), qa);

        __m256i tl0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(them + i)), zero), qa);
        __m256i tl1 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(them + i + 16)), zero), qa);
        __m256i th0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(them + NNUE_HALF_HIDDEN + i)), zero), qa);
        __m256i th1 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(them + NNUE_HALF_HIDDEN + i + 16)), zero), qa);

        __m256i wu0 = _mm256_load_si256((const __m256i *)(w_us + i));
        __m256i wu1 = _mm256_load_si256((const __m256i *)(w_us + i + 16));
        __m256i wt0 = _mm256_load_si256((const __m256i *)(w_them + i));
        __m256i wt1 = _mm256_load_si256((const __m256i *)(w_them + i + 16));

        sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_mullo_epi16(wu0, ul0), uh0));
        sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_mullo_epi16(wu1, ul1), uh1));
        sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_mullo_epi16(wt0, tl0), th0));
        sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_mullo_epi16(wt1, tl1), th1));
    }
    __m256i total = _mm256_add_epi32(_mm256_add_epi32(sum0, sum1),
                                     _mm256_add_epi32(sum2, sum3));
    return nnue_finish(nnue_hsum_epi32_avx2(total), bucket);
}

NNUE_AVX2_FN
static inline int32_t nnue_forward_exact_avx2(const int16_t *us, const int16_t *them, int bucket) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qa = _mm256_set1_epi16(NNUE_QA);
    const int16_t *acc[2] = { us, them };
    __m256i sum = zero;
    for (int side = 0; side < 2; side++) {
        const int16_t *a = acc[side];
        const int16_t *w = g_weights->out_w[bucket] + side * NNUE_HALF_HIDDEN;
        for (int i = 0; i < NNUE_HALF_HIDDEN; i += 16) {
            __m256i cl = _mm256_min_epi16(_mm256_max_epi16(_mm256_loadu_si256((const __m256i *)(a + i)), zero), qa);
            __m256i ch = _mm256_min_epi16(_mm256_max_epi16(_mm256_loadu_si256((const __m256i *)(a + NNUE_HALF_HIDDEN + i)), zero), qa);
            __m256i sq = _mm256_mullo_epi16(cl, ch);
            __m256i wv = _mm256_loadu_si256((const __m256i *)(w + i));
            __m256i ws = _mm256_srai_epi16(wv, 15);
            sum = _mm256_add_epi32(sum, _mm256_mullo_epi32(_mm256_unpacklo_epi16(sq, zero),
                                                           _mm256_unpacklo_epi16(wv, ws)));
            sum = _mm256_add_epi32(sum, _mm256_mullo_epi32(_mm256_unpackhi_epi16(sq, zero),
                                                           _mm256_unpackhi_epi16(wv, ws)));
        }
    }
    return nnue_finish(nnue_hsum_epi32_avx2(sum), bucket);
}
#else
NNUE_AVX2_FN
static inline int32_t nnue_acc_1add_1sub_forward_avx2(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qa = _mm256_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    __m256i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m256i v0 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i)),
                                                       _mm256_load_si256((const __m256i *)(add_us + i))),
                                      _mm256_load_si256((const __m256i *)(sub_us + i)));
        __m256i v1 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i + 16)),
                                                       _mm256_load_si256((const __m256i *)(add_us + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub_us + i + 16)));
        __m256i v2 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i + 32)),
                                                       _mm256_load_si256((const __m256i *)(add_us + i + 32))),
                                      _mm256_load_si256((const __m256i *)(sub_us + i + 32)));
        __m256i v3 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i + 48)),
                                                       _mm256_load_si256((const __m256i *)(add_us + i + 48))),
                                      _mm256_load_si256((const __m256i *)(sub_us + i + 48)));
        _mm256_store_si256((__m256i *)(curr_us + i), v0);
        _mm256_store_si256((__m256i *)(curr_us + i + 16), v1);
        _mm256_store_si256((__m256i *)(curr_us + i + 32), v2);
        _mm256_store_si256((__m256i *)(curr_us + i + 48), v3);

        v0 = _mm256_min_epi16(_mm256_max_epi16(v0, zero), qa);
        v1 = _mm256_min_epi16(_mm256_max_epi16(v1, zero), qa);
        v2 = _mm256_min_epi16(_mm256_max_epi16(v2, zero), qa);
        v3 = _mm256_min_epi16(_mm256_max_epi16(v3, zero), qa);

        sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i)), v0), v0));
        sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i + 16)), v1), v1));
        sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i + 32)), v2), v2));
        sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i + 48)), v3), v3));
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m256i v0 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i)),
                                                       _mm256_load_si256((const __m256i *)(add_them + i))),
                                      _mm256_load_si256((const __m256i *)(sub_them + i)));
        __m256i v1 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i + 16)),
                                                       _mm256_load_si256((const __m256i *)(add_them + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub_them + i + 16)));
        __m256i v2 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i + 32)),
                                                       _mm256_load_si256((const __m256i *)(add_them + i + 32))),
                                      _mm256_load_si256((const __m256i *)(sub_them + i + 32)));
        __m256i v3 = _mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i + 48)),
                                                       _mm256_load_si256((const __m256i *)(add_them + i + 48))),
                                      _mm256_load_si256((const __m256i *)(sub_them + i + 48)));
        _mm256_store_si256((__m256i *)(curr_them + i), v0);
        _mm256_store_si256((__m256i *)(curr_them + i + 16), v1);
        _mm256_store_si256((__m256i *)(curr_them + i + 32), v2);
        _mm256_store_si256((__m256i *)(curr_them + i + 48), v3);

        v0 = _mm256_min_epi16(_mm256_max_epi16(v0, zero), qa);
        v1 = _mm256_min_epi16(_mm256_max_epi16(v1, zero), qa);
        v2 = _mm256_min_epi16(_mm256_max_epi16(v2, zero), qa);
        v3 = _mm256_min_epi16(_mm256_max_epi16(v3, zero), qa);

        sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i)), v0), v0));
        sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i + 16)), v1), v1));
        sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i + 32)), v2), v2));
        sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i + 48)), v3), v3));
    }
    __m256i total = _mm256_add_epi32(_mm256_add_epi32(sum0, sum1),
                                     _mm256_add_epi32(sum2, sum3));
    return nnue_finish(nnue_hsum_epi32_avx2(total), bucket);
}

NNUE_AVX2_FN
static inline int32_t nnue_acc_1add_2sub_forward_avx2(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qa = _mm256_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    __m256i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m256i v0 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i)),
                                                                        _mm256_load_si256((const __m256i *)(add_us + i))),
                                                       _mm256_load_si256((const __m256i *)(sub0_us + i))),
                                      _mm256_load_si256((const __m256i *)(sub1_us + i)));
        __m256i v1 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i + 16)),
                                                                        _mm256_load_si256((const __m256i *)(add_us + i + 16))),
                                                       _mm256_load_si256((const __m256i *)(sub0_us + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub1_us + i + 16)));
        __m256i v2 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i + 32)),
                                                                        _mm256_load_si256((const __m256i *)(add_us + i + 32))),
                                                       _mm256_load_si256((const __m256i *)(sub0_us + i + 32))),
                                      _mm256_load_si256((const __m256i *)(sub1_us + i + 32)));
        __m256i v3 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_us + i + 48)),
                                                                        _mm256_load_si256((const __m256i *)(add_us + i + 48))),
                                                       _mm256_load_si256((const __m256i *)(sub0_us + i + 48))),
                                      _mm256_load_si256((const __m256i *)(sub1_us + i + 48)));
        _mm256_store_si256((__m256i *)(curr_us + i), v0);
        _mm256_store_si256((__m256i *)(curr_us + i + 16), v1);
        _mm256_store_si256((__m256i *)(curr_us + i + 32), v2);
        _mm256_store_si256((__m256i *)(curr_us + i + 48), v3);

        v0 = _mm256_min_epi16(_mm256_max_epi16(v0, zero), qa);
        v1 = _mm256_min_epi16(_mm256_max_epi16(v1, zero), qa);
        v2 = _mm256_min_epi16(_mm256_max_epi16(v2, zero), qa);
        v3 = _mm256_min_epi16(_mm256_max_epi16(v3, zero), qa);

        sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i)), v0), v0));
        sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i + 16)), v1), v1));
        sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i + 32)), v2), v2));
        sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_us + i + 48)), v3), v3));
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 64) {
        __m256i v0 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i)),
                                                                        _mm256_load_si256((const __m256i *)(add_them + i))),
                                                       _mm256_load_si256((const __m256i *)(sub0_them + i))),
                                      _mm256_load_si256((const __m256i *)(sub1_them + i)));
        __m256i v1 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i + 16)),
                                                                        _mm256_load_si256((const __m256i *)(add_them + i + 16))),
                                                       _mm256_load_si256((const __m256i *)(sub0_them + i + 16))),
                                      _mm256_load_si256((const __m256i *)(sub1_them + i + 16)));
        __m256i v2 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i + 32)),
                                                                        _mm256_load_si256((const __m256i *)(add_them + i + 32))),
                                                       _mm256_load_si256((const __m256i *)(sub0_them + i + 32))),
                                      _mm256_load_si256((const __m256i *)(sub1_them + i + 32)));
        __m256i v3 = _mm256_sub_epi16(_mm256_sub_epi16(_mm256_add_epi16(_mm256_load_si256((const __m256i *)(prev_them + i + 48)),
                                                                        _mm256_load_si256((const __m256i *)(add_them + i + 48))),
                                                       _mm256_load_si256((const __m256i *)(sub0_them + i + 48))),
                                      _mm256_load_si256((const __m256i *)(sub1_them + i + 48)));
        _mm256_store_si256((__m256i *)(curr_them + i), v0);
        _mm256_store_si256((__m256i *)(curr_them + i + 16), v1);
        _mm256_store_si256((__m256i *)(curr_them + i + 32), v2);
        _mm256_store_si256((__m256i *)(curr_them + i + 48), v3);

        v0 = _mm256_min_epi16(_mm256_max_epi16(v0, zero), qa);
        v1 = _mm256_min_epi16(_mm256_max_epi16(v1, zero), qa);
        v2 = _mm256_min_epi16(_mm256_max_epi16(v2, zero), qa);
        v3 = _mm256_min_epi16(_mm256_max_epi16(v3, zero), qa);

        sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i)), v0), v0));
        sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i + 16)), v1), v1));
        sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i + 32)), v2), v2));
        sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_mullo_epi16(_mm256_load_si256((const __m256i *)(w_them + i + 48)), v3), v3));
    }
    __m256i total = _mm256_add_epi32(_mm256_add_epi32(sum0, sum1),
                                     _mm256_add_epi32(sum2, sum3));
    return nnue_finish(nnue_hsum_epi32_avx2(total), bucket);
}

NNUE_AVX2_FN
static inline int32_t nnue_forward_avx2(const int16_t *NNUE_RESTRICT us,
                                        const int16_t *NNUE_RESTRICT them, int bucket) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qa = _mm256_set1_epi16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    __m256i sum0 = zero, sum1 = zero, sum2 = zero, sum3 = zero;

    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        __m256i u0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(us + i)), zero), qa);
        __m256i u1 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(us + i + 16)), zero), qa);
        __m256i t0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(them + i)), zero), qa);
        __m256i t1 = _mm256_min_epi16(_mm256_max_epi16(_mm256_load_si256((const __m256i *)(them + i + 16)), zero), qa);

        __m256i wu0 = _mm256_load_si256((const __m256i *)(w_us + i));
        __m256i wu1 = _mm256_load_si256((const __m256i *)(w_us + i + 16));
        __m256i wt0 = _mm256_load_si256((const __m256i *)(w_them + i));
        __m256i wt1 = _mm256_load_si256((const __m256i *)(w_them + i + 16));

        sum0 = _mm256_add_epi32(sum0, _mm256_madd_epi16(_mm256_mullo_epi16(wu0, u0), u0));
        sum1 = _mm256_add_epi32(sum1, _mm256_madd_epi16(_mm256_mullo_epi16(wu1, u1), u1));
        sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(_mm256_mullo_epi16(wt0, t0), t0));
        sum3 = _mm256_add_epi32(sum3, _mm256_madd_epi16(_mm256_mullo_epi16(wt1, t1), t1));
    }
    __m256i total = _mm256_add_epi32(_mm256_add_epi32(sum0, sum1),
                                     _mm256_add_epi32(sum2, sum3));
    return nnue_finish(nnue_hsum_epi32_avx2(total), bucket);
}

NNUE_AVX2_FN
static inline int32_t nnue_forward_exact_avx2(const int16_t *us, const int16_t *them, int bucket) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qa = _mm256_set1_epi16(NNUE_QA);
    const int16_t *acc[2] = { us, them };
    __m256i sum = zero;
    for (int side = 0; side < 2; side++) {
        const int16_t *a = acc[side];
        const int16_t *w = g_weights->out_w[bucket] + side * NNUE_HIDDEN_SIZE;
        for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 16) {
            __m256i c = _mm256_min_epi16(_mm256_max_epi16(_mm256_loadu_si256((const __m256i *)(a + i)), zero), qa);
            __m256i sq = _mm256_mullo_epi16(c, c);          /* v^2 as unsigned 16-bit */
            __m256i wv = _mm256_loadu_si256((const __m256i *)(w + i));
            __m256i ws = _mm256_srai_epi16(wv, 15);         /* sign words for widening */
            sum = _mm256_add_epi32(sum, _mm256_mullo_epi32(_mm256_unpacklo_epi16(sq, zero),
                                                           _mm256_unpacklo_epi16(wv, ws)));
            sum = _mm256_add_epi32(sum, _mm256_mullo_epi32(_mm256_unpackhi_epi16(sq, zero),
                                                           _mm256_unpackhi_epi16(wv, ws)));
        }
    }
    return nnue_finish(nnue_hsum_epi32_avx2(sum), bucket);
}
#endif /* NNUE_PAIRWISE */
#endif /* NNUE_HAVE_AVX2_DISPATCH */

/* ── NEON forward pass (ARM64) ────────────────────────────────────────────
 * Same trick as the AVX2/AVX-512 fast kernels: (w * v) is formed in int16
 * (fits because |w| <= NNUE_FAST_OUT_W_LIMIT and v in [0, QA]), then a
 * widening multiply-accumulate by v gives w * v^2 in int32. Results are
 * bit-identical to nnue_forward_scalar. */
#if defined(NNUE_USE_NEON)
#if NNUE_PAIRWISE
static inline int32_t nnue_acc_1add_1sub_forward_neon(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    int32x4_t s0 = vdupq_n_s32(0), s1 = s0, s2 = s0, s3 = s0;

    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 16) {
        int16x8_t l0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i), vld1q_s16(add_us + i)), vld1q_s16(sub_us + i));
        int16x8_t l1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 8), vld1q_s16(add_us + i + 8)), vld1q_s16(sub_us + i + 8));
        int16x8_t h0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + NNUE_HALF_HIDDEN + i), vld1q_s16(add_us + NNUE_HALF_HIDDEN + i)), vld1q_s16(sub_us + NNUE_HALF_HIDDEN + i));
        int16x8_t h1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + NNUE_HALF_HIDDEN + i + 8), vld1q_s16(add_us + NNUE_HALF_HIDDEN + i + 8)), vld1q_s16(sub_us + NNUE_HALF_HIDDEN + i + 8));
        vst1q_s16(curr_us + i, l0);
        vst1q_s16(curr_us + i + 8, l1);
        vst1q_s16(curr_us + NNUE_HALF_HIDDEN + i, h0);
        vst1q_s16(curr_us + NNUE_HALF_HIDDEN + i + 8, h1);
        l0 = vminq_s16(vmaxq_s16(l0, zero), qa);
        l1 = vminq_s16(vmaxq_s16(l1, zero), qa);
        h0 = vminq_s16(vmaxq_s16(h0, zero), qa);
        h1 = vminq_s16(vmaxq_s16(h1, zero), qa);
        int16x8_t lw0 = vmulq_s16(l0, vld1q_s16(w_us + i));
        int16x8_t lw1 = vmulq_s16(l1, vld1q_s16(w_us + i + 8));
        s0 = vmlal_s16(s0, vget_low_s16(lw0), vget_low_s16(h0));
        s1 = vmlal_high_s16(s1, lw0, h0);
        s2 = vmlal_s16(s2, vget_low_s16(lw1), vget_low_s16(h1));
        s3 = vmlal_high_s16(s3, lw1, h1);
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 16) {
        int16x8_t l0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i), vld1q_s16(add_them + i)), vld1q_s16(sub_them + i));
        int16x8_t l1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 8), vld1q_s16(add_them + i + 8)), vld1q_s16(sub_them + i + 8));
        int16x8_t h0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + NNUE_HALF_HIDDEN + i), vld1q_s16(add_them + NNUE_HALF_HIDDEN + i)), vld1q_s16(sub_them + NNUE_HALF_HIDDEN + i));
        int16x8_t h1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + NNUE_HALF_HIDDEN + i + 8), vld1q_s16(add_them + NNUE_HALF_HIDDEN + i + 8)), vld1q_s16(sub_them + NNUE_HALF_HIDDEN + i + 8));
        vst1q_s16(curr_them + i, l0);
        vst1q_s16(curr_them + i + 8, l1);
        vst1q_s16(curr_them + NNUE_HALF_HIDDEN + i, h0);
        vst1q_s16(curr_them + NNUE_HALF_HIDDEN + i + 8, h1);
        l0 = vminq_s16(vmaxq_s16(l0, zero), qa);
        l1 = vminq_s16(vmaxq_s16(l1, zero), qa);
        h0 = vminq_s16(vmaxq_s16(h0, zero), qa);
        h1 = vminq_s16(vmaxq_s16(h1, zero), qa);
        int16x8_t lw0 = vmulq_s16(l0, vld1q_s16(w_them + i));
        int16x8_t lw1 = vmulq_s16(l1, vld1q_s16(w_them + i + 8));
        s0 = vmlal_s16(s0, vget_low_s16(lw0), vget_low_s16(h0));
        s1 = vmlal_high_s16(s1, lw0, h0);
        s2 = vmlal_s16(s2, vget_low_s16(lw1), vget_low_s16(h1));
        s3 = vmlal_high_s16(s3, lw1, h1);
    }
    return nnue_finish(vaddvq_s32(vaddq_s32(vaddq_s32(s0, s1), vaddq_s32(s2, s3))), bucket);
}

static inline int32_t nnue_acc_1add_2sub_forward_neon(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    int32x4_t s0 = vdupq_n_s32(0), s1 = s0, s2 = s0, s3 = s0;

    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 16) {
        int16x8_t l0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i), vld1q_s16(add_us + i)), vld1q_s16(sub0_us + i)), vld1q_s16(sub1_us + i));
        int16x8_t l1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 8), vld1q_s16(add_us + i + 8)), vld1q_s16(sub0_us + i + 8)), vld1q_s16(sub1_us + i + 8));
        int16x8_t h0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + NNUE_HALF_HIDDEN + i), vld1q_s16(add_us + NNUE_HALF_HIDDEN + i)), vld1q_s16(sub0_us + NNUE_HALF_HIDDEN + i)), vld1q_s16(sub1_us + NNUE_HALF_HIDDEN + i));
        int16x8_t h1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + NNUE_HALF_HIDDEN + i + 8), vld1q_s16(add_us + NNUE_HALF_HIDDEN + i + 8)), vld1q_s16(sub0_us + NNUE_HALF_HIDDEN + i + 8)), vld1q_s16(sub1_us + NNUE_HALF_HIDDEN + i + 8));
        vst1q_s16(curr_us + i, l0);
        vst1q_s16(curr_us + i + 8, l1);
        vst1q_s16(curr_us + NNUE_HALF_HIDDEN + i, h0);
        vst1q_s16(curr_us + NNUE_HALF_HIDDEN + i + 8, h1);
        l0 = vminq_s16(vmaxq_s16(l0, zero), qa);
        l1 = vminq_s16(vmaxq_s16(l1, zero), qa);
        h0 = vminq_s16(vmaxq_s16(h0, zero), qa);
        h1 = vminq_s16(vmaxq_s16(h1, zero), qa);
        int16x8_t lw0 = vmulq_s16(l0, vld1q_s16(w_us + i));
        int16x8_t lw1 = vmulq_s16(l1, vld1q_s16(w_us + i + 8));
        s0 = vmlal_s16(s0, vget_low_s16(lw0), vget_low_s16(h0));
        s1 = vmlal_high_s16(s1, lw0, h0);
        s2 = vmlal_s16(s2, vget_low_s16(lw1), vget_low_s16(h1));
        s3 = vmlal_high_s16(s3, lw1, h1);
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 16) {
        int16x8_t l0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i), vld1q_s16(add_them + i)), vld1q_s16(sub0_them + i)), vld1q_s16(sub1_them + i));
        int16x8_t l1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 8), vld1q_s16(add_them + i + 8)), vld1q_s16(sub0_them + i + 8)), vld1q_s16(sub1_them + i + 8));
        int16x8_t h0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + NNUE_HALF_HIDDEN + i), vld1q_s16(add_them + NNUE_HALF_HIDDEN + i)), vld1q_s16(sub0_them + NNUE_HALF_HIDDEN + i)), vld1q_s16(sub1_them + NNUE_HALF_HIDDEN + i));
        int16x8_t h1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + NNUE_HALF_HIDDEN + i + 8), vld1q_s16(add_them + NNUE_HALF_HIDDEN + i + 8)), vld1q_s16(sub0_them + NNUE_HALF_HIDDEN + i + 8)), vld1q_s16(sub1_them + NNUE_HALF_HIDDEN + i + 8));
        vst1q_s16(curr_them + i, l0);
        vst1q_s16(curr_them + i + 8, l1);
        vst1q_s16(curr_them + NNUE_HALF_HIDDEN + i, h0);
        vst1q_s16(curr_them + NNUE_HALF_HIDDEN + i + 8, h1);
        l0 = vminq_s16(vmaxq_s16(l0, zero), qa);
        l1 = vminq_s16(vmaxq_s16(l1, zero), qa);
        h0 = vminq_s16(vmaxq_s16(h0, zero), qa);
        h1 = vminq_s16(vmaxq_s16(h1, zero), qa);
        int16x8_t lw0 = vmulq_s16(l0, vld1q_s16(w_them + i));
        int16x8_t lw1 = vmulq_s16(l1, vld1q_s16(w_them + i + 8));
        s0 = vmlal_s16(s0, vget_low_s16(lw0), vget_low_s16(h0));
        s1 = vmlal_high_s16(s1, lw0, h0);
        s2 = vmlal_s16(s2, vget_low_s16(lw1), vget_low_s16(h1));
        s3 = vmlal_high_s16(s3, lw1, h1);
    }
    return nnue_finish(vaddvq_s32(vaddq_s32(vaddq_s32(s0, s1), vaddq_s32(s2, s3))), bucket);
}

static inline int32_t nnue_forward_neon(const int16_t *NNUE_RESTRICT us,
                                        const int16_t *NNUE_RESTRICT them, int bucket) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    int32x4_t s0 = vdupq_n_s32(0), s1 = s0, s2 = s0, s3 = s0;

    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 8) {
        int16x8_t ul = vminq_s16(vmaxq_s16(vld1q_s16(us + i), zero), qa);
        int16x8_t uh = vminq_s16(vmaxq_s16(vld1q_s16(us + NNUE_HALF_HIDDEN + i), zero), qa);
        int16x8_t tl = vminq_s16(vmaxq_s16(vld1q_s16(them + i), zero), qa);
        int16x8_t th = vminq_s16(vmaxq_s16(vld1q_s16(them + NNUE_HALF_HIDDEN + i), zero), qa);
        int16x8_t uw = vmulq_s16(ul, vld1q_s16(w_us + i));
        int16x8_t tw = vmulq_s16(tl, vld1q_s16(w_them + i));
        s0 = vmlal_s16(s0, vget_low_s16(uw), vget_low_s16(uh));
        s1 = vmlal_high_s16(s1, uw, uh);
        s2 = vmlal_s16(s2, vget_low_s16(tw), vget_low_s16(th));
        s3 = vmlal_high_s16(s3, tw, th);
    }
    return nnue_finish(vaddvq_s32(vaddq_s32(vaddq_s32(s0, s1), vaddq_s32(s2, s3))), bucket);
}

static inline int32_t nnue_forward_exact_neon(const int16_t *us, const int16_t *them, int bucket) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(NNUE_QA);
    const int16_t *acc[2] = { us, them };
    int32x4_t s0 = vdupq_n_s32(0), s1 = s0;
    for (int side = 0; side < 2; side++) {
        const int16_t *a = acc[side];
        const int16_t *w = g_weights->out_w[bucket] + side * NNUE_HALF_HIDDEN;
        for (int i = 0; i < NNUE_HALF_HIDDEN; i += 8) {
            uint16x8_t cl = vreinterpretq_u16_s16(vminq_s16(vmaxq_s16(vld1q_s16(a + i), zero), qa));
            uint16x8_t ch = vreinterpretq_u16_s16(vminq_s16(vmaxq_s16(vld1q_s16(a + NNUE_HALF_HIDDEN + i), zero), qa));
            uint16x8_t sq = vmulq_u16(cl, ch);
            int16x8_t wv = vld1q_s16(w + i);
            s0 = vmlaq_s32(s0, vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(sq))), vmovl_s16(vget_low_s16(wv)));
            s1 = vmlaq_s32(s1, vreinterpretq_s32_u32(vmovl_high_u16(sq)), vmovl_high_s16(wv));
        }
    }
    return nnue_finish(vaddvq_s32(vaddq_s32(s0, s1)), bucket);
}
#else
static inline int32_t nnue_acc_1add_1sub_forward_neon(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    int32x4_t s0 = vdupq_n_s32(0), s1 = s0, s2 = s0, s3 = s0;
    int32x4_t s4 = s0, s5 = s0, s6 = s0, s7 = s0;

    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        int16x8_t v0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i),      vld1q_s16(add_us + i)),      vld1q_s16(sub_us + i));
        int16x8_t v1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 8),  vld1q_s16(add_us + i + 8)),  vld1q_s16(sub_us + i + 8));
        int16x8_t v2 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 16), vld1q_s16(add_us + i + 16)), vld1q_s16(sub_us + i + 16));
        int16x8_t v3 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 24), vld1q_s16(add_us + i + 24)), vld1q_s16(sub_us + i + 24));
        vst1q_s16(curr_us + i,      v0);
        vst1q_s16(curr_us + i + 8,  v1);
        vst1q_s16(curr_us + i + 16, v2);
        vst1q_s16(curr_us + i + 24, v3);
        int16x8_t u0 = vminq_s16(vmaxq_s16(v0, zero), qa);
        int16x8_t u1 = vminq_s16(vmaxq_s16(v1, zero), qa);
        int16x8_t u2 = vminq_s16(vmaxq_s16(v2, zero), qa);
        int16x8_t u3 = vminq_s16(vmaxq_s16(v3, zero), qa);
        int16x8_t uw0 = vmulq_s16(u0, vld1q_s16(w_us + i));
        int16x8_t uw1 = vmulq_s16(u1, vld1q_s16(w_us + i + 8));
        int16x8_t uw2 = vmulq_s16(u2, vld1q_s16(w_us + i + 16));
        int16x8_t uw3 = vmulq_s16(u3, vld1q_s16(w_us + i + 24));
        s0 = vmlal_s16(s0, vget_low_s16(uw0), vget_low_s16(u0));
        s1 = vmlal_high_s16(s1, uw0, u0);
        s2 = vmlal_s16(s2, vget_low_s16(uw1), vget_low_s16(u1));
        s3 = vmlal_high_s16(s3, uw1, u1);
        s4 = vmlal_s16(s4, vget_low_s16(uw2), vget_low_s16(u2));
        s5 = vmlal_high_s16(s5, uw2, u2);
        s6 = vmlal_s16(s6, vget_low_s16(uw3), vget_low_s16(u3));
        s7 = vmlal_high_s16(s7, uw3, u3);
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        int16x8_t v0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i),      vld1q_s16(add_them + i)),      vld1q_s16(sub_them + i));
        int16x8_t v1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 8),  vld1q_s16(add_them + i + 8)),  vld1q_s16(sub_them + i + 8));
        int16x8_t v2 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 16), vld1q_s16(add_them + i + 16)), vld1q_s16(sub_them + i + 16));
        int16x8_t v3 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 24), vld1q_s16(add_them + i + 24)), vld1q_s16(sub_them + i + 24));
        vst1q_s16(curr_them + i,      v0);
        vst1q_s16(curr_them + i + 8,  v1);
        vst1q_s16(curr_them + i + 16, v2);
        vst1q_s16(curr_them + i + 24, v3);
        int16x8_t t0 = vminq_s16(vmaxq_s16(v0, zero), qa);
        int16x8_t t1 = vminq_s16(vmaxq_s16(v1, zero), qa);
        int16x8_t t2 = vminq_s16(vmaxq_s16(v2, zero), qa);
        int16x8_t t3 = vminq_s16(vmaxq_s16(v3, zero), qa);
        int16x8_t tw0 = vmulq_s16(t0, vld1q_s16(w_them + i));
        int16x8_t tw1 = vmulq_s16(t1, vld1q_s16(w_them + i + 8));
        int16x8_t tw2 = vmulq_s16(t2, vld1q_s16(w_them + i + 16));
        int16x8_t tw3 = vmulq_s16(t3, vld1q_s16(w_them + i + 24));
        s0 = vmlal_s16(s0, vget_low_s16(tw0), vget_low_s16(t0));
        s1 = vmlal_high_s16(s1, tw0, t0);
        s2 = vmlal_s16(s2, vget_low_s16(tw1), vget_low_s16(t1));
        s3 = vmlal_high_s16(s3, tw1, t1);
        s4 = vmlal_s16(s4, vget_low_s16(tw2), vget_low_s16(t2));
        s5 = vmlal_high_s16(s5, tw2, t2);
        s6 = vmlal_s16(s6, vget_low_s16(tw3), vget_low_s16(t3));
        s7 = vmlal_high_s16(s7, tw3, t3);
    }
    int32x4_t sa = vaddq_s32(vaddq_s32(s0, s1), vaddq_s32(s2, s3));
    int32x4_t sb = vaddq_s32(vaddq_s32(s4, s5), vaddq_s32(s6, s7));
    return nnue_finish(vaddvq_s32(vaddq_s32(sa, sb)), bucket);
}

static inline int32_t nnue_acc_1add_2sub_forward_neon(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    int32x4_t s0 = vdupq_n_s32(0), s1 = s0, s2 = s0, s3 = s0;
    int32x4_t s4 = s0, s5 = s0, s6 = s0, s7 = s0;

    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        int16x8_t v0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i),      vld1q_s16(add_us + i)),      vld1q_s16(sub0_us + i)),      vld1q_s16(sub1_us + i));
        int16x8_t v1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 8),  vld1q_s16(add_us + i + 8)),  vld1q_s16(sub0_us + i + 8)),  vld1q_s16(sub1_us + i + 8));
        int16x8_t v2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 16), vld1q_s16(add_us + i + 16)), vld1q_s16(sub0_us + i + 16)), vld1q_s16(sub1_us + i + 16));
        int16x8_t v3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 24), vld1q_s16(add_us + i + 24)), vld1q_s16(sub0_us + i + 24)), vld1q_s16(sub1_us + i + 24));
        vst1q_s16(curr_us + i,      v0);
        vst1q_s16(curr_us + i + 8,  v1);
        vst1q_s16(curr_us + i + 16, v2);
        vst1q_s16(curr_us + i + 24, v3);
        int16x8_t u0 = vminq_s16(vmaxq_s16(v0, zero), qa);
        int16x8_t u1 = vminq_s16(vmaxq_s16(v1, zero), qa);
        int16x8_t u2 = vminq_s16(vmaxq_s16(v2, zero), qa);
        int16x8_t u3 = vminq_s16(vmaxq_s16(v3, zero), qa);
        int16x8_t uw0 = vmulq_s16(u0, vld1q_s16(w_us + i));
        int16x8_t uw1 = vmulq_s16(u1, vld1q_s16(w_us + i + 8));
        int16x8_t uw2 = vmulq_s16(u2, vld1q_s16(w_us + i + 16));
        int16x8_t uw3 = vmulq_s16(u3, vld1q_s16(w_us + i + 24));
        s0 = vmlal_s16(s0, vget_low_s16(uw0), vget_low_s16(u0));
        s1 = vmlal_high_s16(s1, uw0, u0);
        s2 = vmlal_s16(s2, vget_low_s16(uw1), vget_low_s16(u1));
        s3 = vmlal_high_s16(s3, uw1, u1);
        s4 = vmlal_s16(s4, vget_low_s16(uw2), vget_low_s16(u2));
        s5 = vmlal_high_s16(s5, uw2, u2);
        s6 = vmlal_s16(s6, vget_low_s16(uw3), vget_low_s16(u3));
        s7 = vmlal_high_s16(s7, uw3, u3);
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        int16x8_t v0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i),      vld1q_s16(add_them + i)),      vld1q_s16(sub0_them + i)),      vld1q_s16(sub1_them + i));
        int16x8_t v1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 8),  vld1q_s16(add_them + i + 8)),  vld1q_s16(sub0_them + i + 8)),  vld1q_s16(sub1_them + i + 8));
        int16x8_t v2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 16), vld1q_s16(add_them + i + 16)), vld1q_s16(sub0_them + i + 16)), vld1q_s16(sub1_them + i + 16));
        int16x8_t v3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 24), vld1q_s16(add_them + i + 24)), vld1q_s16(sub0_them + i + 24)), vld1q_s16(sub1_them + i + 24));
        vst1q_s16(curr_them + i,      v0);
        vst1q_s16(curr_them + i + 8,  v1);
        vst1q_s16(curr_them + i + 16, v2);
        vst1q_s16(curr_them + i + 24, v3);
        int16x8_t t0 = vminq_s16(vmaxq_s16(v0, zero), qa);
        int16x8_t t1 = vminq_s16(vmaxq_s16(v1, zero), qa);
        int16x8_t t2 = vminq_s16(vmaxq_s16(v2, zero), qa);
        int16x8_t t3 = vminq_s16(vmaxq_s16(v3, zero), qa);
        int16x8_t tw0 = vmulq_s16(t0, vld1q_s16(w_them + i));
        int16x8_t tw1 = vmulq_s16(t1, vld1q_s16(w_them + i + 8));
        int16x8_t tw2 = vmulq_s16(t2, vld1q_s16(w_them + i + 16));
        int16x8_t tw3 = vmulq_s16(t3, vld1q_s16(w_them + i + 24));
        s0 = vmlal_s16(s0, vget_low_s16(tw0), vget_low_s16(t0));
        s1 = vmlal_high_s16(s1, tw0, t0);
        s2 = vmlal_s16(s2, vget_low_s16(tw1), vget_low_s16(t1));
        s3 = vmlal_high_s16(s3, tw1, t1);
        s4 = vmlal_s16(s4, vget_low_s16(tw2), vget_low_s16(t2));
        s5 = vmlal_high_s16(s5, tw2, t2);
        s6 = vmlal_s16(s6, vget_low_s16(tw3), vget_low_s16(t3));
        s7 = vmlal_high_s16(s7, tw3, t3);
    }
    int32x4_t sa = vaddq_s32(vaddq_s32(s0, s1), vaddq_s32(s2, s3));
    int32x4_t sb = vaddq_s32(vaddq_s32(s4, s5), vaddq_s32(s6, s7));
    return nnue_finish(vaddvq_s32(vaddq_s32(sa, sb)), bucket);
}

static inline int32_t nnue_forward_neon(const int16_t *NNUE_RESTRICT us,
                                        const int16_t *NNUE_RESTRICT them, int bucket) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(NNUE_QA);
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    int32x4_t s0 = vdupq_n_s32(0), s1 = s0, s2 = s0, s3 = s0;
    int32x4_t s4 = s0, s5 = s0, s6 = s0, s7 = s0;

    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 16) {
        int16x8_t u0 = vminq_s16(vmaxq_s16(vld1q_s16(us + i), zero), qa);
        int16x8_t u1 = vminq_s16(vmaxq_s16(vld1q_s16(us + i + 8), zero), qa);
        int16x8_t t0 = vminq_s16(vmaxq_s16(vld1q_s16(them + i), zero), qa);
        int16x8_t t1 = vminq_s16(vmaxq_s16(vld1q_s16(them + i + 8), zero), qa);
        int16x8_t uw0 = vmulq_s16(u0, vld1q_s16(w_us + i));
        int16x8_t uw1 = vmulq_s16(u1, vld1q_s16(w_us + i + 8));
        int16x8_t tw0 = vmulq_s16(t0, vld1q_s16(w_them + i));
        int16x8_t tw1 = vmulq_s16(t1, vld1q_s16(w_them + i + 8));
        s0 = vmlal_s16(s0, vget_low_s16(uw0), vget_low_s16(u0));
        s1 = vmlal_high_s16(s1, uw0, u0);
        s2 = vmlal_s16(s2, vget_low_s16(uw1), vget_low_s16(u1));
        s3 = vmlal_high_s16(s3, uw1, u1);
        s4 = vmlal_s16(s4, vget_low_s16(tw0), vget_low_s16(t0));
        s5 = vmlal_high_s16(s5, tw0, t0);
        s6 = vmlal_s16(s6, vget_low_s16(tw1), vget_low_s16(t1));
        s7 = vmlal_high_s16(s7, tw1, t1);
    }
    int32x4_t su = vaddq_s32(vaddq_s32(s0, s1), vaddq_s32(s2, s3));
    int32x4_t st = vaddq_s32(vaddq_s32(s4, s5), vaddq_s32(s6, s7));
    return nnue_finish(vaddvq_s32(vaddq_s32(su, st)), bucket);
}

/* Exact variant for nets with |out_w| > 128: v^2 (<= 65025) is widened to
 * 32 bits and multiplied by the sign-extended weight. */
static inline int32_t nnue_forward_exact_neon(const int16_t *us, const int16_t *them, int bucket) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(NNUE_QA);
    const int16_t *acc[2] = { us, them };
    int32x4_t s0 = vdupq_n_s32(0), s1 = s0;
    for (int side = 0; side < 2; side++) {
        const int16_t *a = acc[side];
        const int16_t *w = g_weights->out_w[bucket] + side * NNUE_HIDDEN_SIZE;
        for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 8) {
            uint16x8_t c = vreinterpretq_u16_s16(vminq_s16(vmaxq_s16(vld1q_s16(a + i), zero), qa));
            uint16x8_t sq = vmulq_u16(c, c);              /* v^2 as unsigned 16-bit */
            int16x8_t wv = vld1q_s16(w + i);
            s0 = vmlaq_s32(s0, vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(sq))), vmovl_s16(vget_low_s16(wv)));
            s1 = vmlaq_s32(s1, vreinterpretq_s32_u32(vmovl_high_u16(sq)), vmovl_high_s16(wv));
        }
    }
    return nnue_finish(vaddvq_s32(vaddq_s32(s0, s1)), bucket);
}
#endif /* NNUE_PAIRWISE */
#endif /* NNUE_USE_NEON */

/* ── NEON accumulator kernels (ARM64) ──────────────────────────────────── */
#if defined(NNUE_USE_NEON)
#define NNUE_TILE_REGS_NEON 16  /* 16 q-regs x 8 lanes = 128 int16 per tile */

static inline void nnue_acc_apply_neon(int16_t *dst, const int16_t *src,
                                       const int16_t *const *adds, int n_add,
                                       const int16_t *const *subs, int n_sub) {
    int base = 0;
    for (; base + 128 <= NNUE_HIDDEN_SIZE; base += 128) {
        int16x8_t r[NNUE_TILE_REGS_NEON];
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_NEON; k++)
            r[k] = vld1q_s16(src + base + 8 * k);
        for (int a = 0; a < n_add; a++) {
            const int16_t *row = adds[a] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_NEON; k++)
                r[k] = vaddq_s16(r[k], vld1q_s16(row + 8 * k));
        }
        for (int s = 0; s < n_sub; s++) {
            const int16_t *row = subs[s] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_NEON; k++)
                r[k] = vsubq_s16(r[k], vld1q_s16(row + 8 * k));
        }
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_NEON; k++)
            vst1q_s16(dst + base + 8 * k, r[k]);
    }
    for (; base < NNUE_HIDDEN_SIZE; base++) {
        int16_t v = src[base];
        for (int a = 0; a < n_add; a++) v = (int16_t)(v + adds[a][base]);
        for (int s = 0; s < n_sub; s++) v = (int16_t)(v - subs[s][base]);
        dst[base] = v;
    }
}

static inline void nnue_acc_apply_finny_neon(int16_t *NNUE_RESTRICT dst,
                                             int16_t *NNUE_RESTRICT cache,
                                             const int16_t *const *adds, int n_add,
                                             const int16_t *const *subs, int n_sub) {
    int base = 0;
    for (; base + 128 <= NNUE_HIDDEN_SIZE; base += 128) {
        int16x8_t r[NNUE_TILE_REGS_NEON];
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_NEON; k++)
            r[k] = vld1q_s16(cache + base + 8 * k);
        for (int a = 0; a < n_add; a++) {
            const int16_t *row = adds[a] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_NEON; k++)
                r[k] = vaddq_s16(r[k], vld1q_s16(row + 8 * k));
        }
        for (int s = 0; s < n_sub; s++) {
            const int16_t *row = subs[s] + base;
            NNUE_UNROLL
            for (int k = 0; k < NNUE_TILE_REGS_NEON; k++)
                r[k] = vsubq_s16(r[k], vld1q_s16(row + 8 * k));
        }
        NNUE_UNROLL
        for (int k = 0; k < NNUE_TILE_REGS_NEON; k++) {
            vst1q_s16(cache + base + 8 * k, r[k]);
            vst1q_s16(dst + base + 8 * k, r[k]);
        }
    }
    for (; base < NNUE_HIDDEN_SIZE; base++) {
        int16_t v = cache[base];
        for (int a = 0; a < n_add; a++) v = (int16_t)(v + adds[a][base]);
        for (int s = 0; s < n_sub; s++) v = (int16_t)(v - subs[s][base]);
        cache[base] = v;
        dst[base] = v;
    }
}

static inline void nnue_acc_1add_1sub_neon(int16_t *NNUE_RESTRICT curr,
                                           const int16_t *NNUE_RESTRICT prev,
                                           const int16_t *NNUE_RESTRICT row_add,
                                           const int16_t *NNUE_RESTRICT row_sub) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 64) {
        int16x8_t r0 = vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 0),  vld1q_s16(row_add + base + 0)),  vld1q_s16(row_sub + base + 0));
        int16x8_t r1 = vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 8),  vld1q_s16(row_add + base + 8)),  vld1q_s16(row_sub + base + 8));
        int16x8_t r2 = vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 16), vld1q_s16(row_add + base + 16)), vld1q_s16(row_sub + base + 16));
        int16x8_t r3 = vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 24), vld1q_s16(row_add + base + 24)), vld1q_s16(row_sub + base + 24));
        int16x8_t r4 = vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 32), vld1q_s16(row_add + base + 32)), vld1q_s16(row_sub + base + 32));
        int16x8_t r5 = vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 40), vld1q_s16(row_add + base + 40)), vld1q_s16(row_sub + base + 40));
        int16x8_t r6 = vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 48), vld1q_s16(row_add + base + 48)), vld1q_s16(row_sub + base + 48));
        int16x8_t r7 = vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 56), vld1q_s16(row_add + base + 56)), vld1q_s16(row_sub + base + 56));
        vst1q_s16(curr + base + 0,  r0);
        vst1q_s16(curr + base + 8,  r1);
        vst1q_s16(curr + base + 16, r2);
        vst1q_s16(curr + base + 24, r3);
        vst1q_s16(curr + base + 32, r4);
        vst1q_s16(curr + base + 40, r5);
        vst1q_s16(curr + base + 48, r6);
        vst1q_s16(curr + base + 56, r7);
    }
}

static inline void nnue_acc_1add_2sub_neon(int16_t *NNUE_RESTRICT curr,
                                           const int16_t *NNUE_RESTRICT prev,
                                           const int16_t *NNUE_RESTRICT row_add,
                                           const int16_t *NNUE_RESTRICT row_sub0,
                                           const int16_t *NNUE_RESTRICT row_sub1) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 64) {
        int16x8_t r0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 0),  vld1q_s16(row_add + base + 0)),  vld1q_s16(row_sub0 + base + 0)),  vld1q_s16(row_sub1 + base + 0));
        int16x8_t r1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 8),  vld1q_s16(row_add + base + 8)),  vld1q_s16(row_sub0 + base + 8)),  vld1q_s16(row_sub1 + base + 8));
        int16x8_t r2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 16), vld1q_s16(row_add + base + 16)), vld1q_s16(row_sub0 + base + 16)), vld1q_s16(row_sub1 + base + 16));
        int16x8_t r3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 24), vld1q_s16(row_add + base + 24)), vld1q_s16(row_sub0 + base + 24)), vld1q_s16(row_sub1 + base + 24));
        int16x8_t r4 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 32), vld1q_s16(row_add + base + 32)), vld1q_s16(row_sub0 + base + 32)), vld1q_s16(row_sub1 + base + 32));
        int16x8_t r5 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 40), vld1q_s16(row_add + base + 40)), vld1q_s16(row_sub0 + base + 40)), vld1q_s16(row_sub1 + base + 40));
        int16x8_t r6 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 48), vld1q_s16(row_add + base + 48)), vld1q_s16(row_sub0 + base + 48)), vld1q_s16(row_sub1 + base + 48));
        int16x8_t r7 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev + base + 56), vld1q_s16(row_add + base + 56)), vld1q_s16(row_sub0 + base + 56)), vld1q_s16(row_sub1 + base + 56));
        vst1q_s16(curr + base + 0,  r0);
        vst1q_s16(curr + base + 8,  r1);
        vst1q_s16(curr + base + 16, r2);
        vst1q_s16(curr + base + 24, r3);
        vst1q_s16(curr + base + 32, r4);
        vst1q_s16(curr + base + 40, r5);
        vst1q_s16(curr + base + 48, r6);
        vst1q_s16(curr + base + 56, r7);
    }
}
#endif /* NNUE_USE_NEON */

/* ── Scalar (exact reference; compilers auto-vectorize these) ────────────── */
static inline void nnue_acc_apply_scalar(int16_t *dst, const int16_t *src,
                                         const int16_t *const *adds, int n_add,
                                         const int16_t *const *subs, int n_sub) {
    if (dst != src) memcpy(dst, src, NNUE_HIDDEN_SIZE * sizeof(int16_t));
    for (int a = 0; a < n_add; a++)
        for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) dst[i] = (int16_t)(dst[i] + adds[a][i]);
    for (int s = 0; s < n_sub; s++)
        for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) dst[i] = (int16_t)(dst[i] - subs[s][i]);
}

static inline void nnue_acc_apply_finny_scalar(int16_t *NNUE_RESTRICT dst,
                                               int16_t *NNUE_RESTRICT cache,
                                               const int16_t *const *adds, int n_add,
                                               const int16_t *const *subs, int n_sub) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 128) {
        int16_t tile[128];
        memcpy(tile, cache + base, sizeof(tile));
        for (int a = 0; a < n_add; a++) {
            const int16_t *row = adds[a] + base;
            for (int i = 0; i < 128; i++) tile[i] = (int16_t)(tile[i] + row[i]);
        }
        for (int s = 0; s < n_sub; s++) {
            const int16_t *row = subs[s] + base;
            for (int i = 0; i < 128; i++) tile[i] = (int16_t)(tile[i] - row[i]);
        }
        memcpy(cache + base, tile, sizeof(tile));
        memcpy(dst + base, tile, sizeof(tile));
    }
}

static inline void nnue_acc_1add_1sub_scalar(int16_t *NNUE_RESTRICT curr,
                                             const int16_t *NNUE_RESTRICT prev,
                                             const int16_t *NNUE_RESTRICT row_add,
                                             const int16_t *NNUE_RESTRICT row_sub) {
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i++)
        curr[i] = (int16_t)(prev[i] + row_add[i] - row_sub[i]);
}

static inline void nnue_acc_1add_2sub_scalar(int16_t *NNUE_RESTRICT curr,
                                             const int16_t *NNUE_RESTRICT prev,
                                             const int16_t *NNUE_RESTRICT row_add,
                                             const int16_t *NNUE_RESTRICT row_sub0,
                                             const int16_t *NNUE_RESTRICT row_sub1) {
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i++)
        curr[i] = (int16_t)(prev[i] + row_add[i] - row_sub0[i] - row_sub1[i]);
}

static inline int32_t screlu(int16_t v) {
    int32_t c = v;
    if (c < 0) c = 0;
    else if (c > NNUE_QA) c = NNUE_QA;
    return c * c;
}

static inline int32_t crelu(int16_t v) {
    int32_t c = v;
    if (c < 0) c = 0;
    else if (c > NNUE_QA) c = NNUE_QA;
    return c;
}

#if NNUE_PAIRWISE
static inline int32_t nnue_acc_1add_1sub_forward_scalar(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    int32_t sum = 0;
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    for (int i = 0; i < NNUE_HALF_HIDDEN; i++) {
        int16_t lu = (int16_t)(prev_us[i] + add_us[i] - sub_us[i]);
        int16_t hu = (int16_t)(prev_us[NNUE_HALF_HIDDEN + i] + add_us[NNUE_HALF_HIDDEN + i] - sub_us[NNUE_HALF_HIDDEN + i]);
        curr_us[i] = lu;
        curr_us[NNUE_HALF_HIDDEN + i] = hu;
        sum += crelu(lu) * crelu(hu) * (int32_t)w_us[i];
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i++) {
        int16_t lt = (int16_t)(prev_them[i] + add_them[i] - sub_them[i]);
        int16_t ht = (int16_t)(prev_them[NNUE_HALF_HIDDEN + i] + add_them[NNUE_HALF_HIDDEN + i] - sub_them[NNUE_HALF_HIDDEN + i]);
        curr_them[i] = lt;
        curr_them[NNUE_HALF_HIDDEN + i] = ht;
        sum += crelu(lt) * crelu(ht) * (int32_t)w_them[i];
    }
    return nnue_finish(sum, bucket);
}

static inline int32_t nnue_acc_1add_2sub_forward_scalar(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    int32_t sum = 0;
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    for (int i = 0; i < NNUE_HALF_HIDDEN; i++) {
        int16_t lu = (int16_t)(prev_us[i] + add_us[i] - sub0_us[i] - sub1_us[i]);
        int16_t hu = (int16_t)(prev_us[NNUE_HALF_HIDDEN + i] + add_us[NNUE_HALF_HIDDEN + i] - sub0_us[NNUE_HALF_HIDDEN + i] - sub1_us[NNUE_HALF_HIDDEN + i]);
        curr_us[i] = lu;
        curr_us[NNUE_HALF_HIDDEN + i] = hu;
        sum += crelu(lu) * crelu(hu) * (int32_t)w_us[i];
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i++) {
        int16_t lt = (int16_t)(prev_them[i] + add_them[i] - sub0_them[i] - sub1_them[i]);
        int16_t ht = (int16_t)(prev_them[NNUE_HALF_HIDDEN + i] + add_them[NNUE_HALF_HIDDEN + i] - sub0_them[NNUE_HALF_HIDDEN + i] - sub1_them[NNUE_HALF_HIDDEN + i]);
        curr_them[i] = lt;
        curr_them[NNUE_HALF_HIDDEN + i] = ht;
        sum += crelu(lt) * crelu(ht) * (int32_t)w_them[i];
    }
    return nnue_finish(sum, bucket);
}

static inline int32_t nnue_forward_scalar(const int16_t *NNUE_RESTRICT us,
                                          const int16_t *NNUE_RESTRICT them, int bucket) {
    int32_t sum = 0;
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HALF_HIDDEN;
    for (int i = 0; i < NNUE_HALF_HIDDEN; i++) {
        sum += crelu(us[i]) * crelu(us[NNUE_HALF_HIDDEN + i]) * (int32_t)w_us[i] +
               crelu(them[i]) * crelu(them[NNUE_HALF_HIDDEN + i]) * (int32_t)w_them[i];
    }
    return nnue_finish(sum, bucket);
}
#else
static inline int32_t nnue_acc_1add_1sub_forward_scalar(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    int32_t sum = 0;
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) {
        int16_t vu = (int16_t)(prev_us[i] + add_us[i] - sub_us[i]);
        curr_us[i] = vu;
        sum += screlu(vu) * (int32_t)w_us[i];
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) {
        int16_t vt = (int16_t)(prev_them[i] + add_them[i] - sub_them[i]);
        curr_them[i] = vt;
        sum += screlu(vt) * (int32_t)w_them[i];
    }
    return nnue_finish(sum, bucket);
}

static inline int32_t nnue_acc_1add_2sub_forward_scalar(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    int32_t sum = 0;
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) {
        int16_t vu = (int16_t)(prev_us[i] + add_us[i] - sub0_us[i] - sub1_us[i]);
        curr_us[i] = vu;
        sum += screlu(vu) * (int32_t)w_us[i];
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) {
        int16_t vt = (int16_t)(prev_them[i] + add_them[i] - sub0_them[i] - sub1_them[i]);
        curr_them[i] = vt;
        sum += screlu(vt) * (int32_t)w_them[i];
    }
    return nnue_finish(sum, bucket);
}

static inline int32_t nnue_forward_scalar(const int16_t *NNUE_RESTRICT us,
                                          const int16_t *NNUE_RESTRICT them, int bucket) {
    int32_t sum = 0;
    const int16_t *NNUE_RESTRICT w_us = g_weights->out_w[bucket];
    const int16_t *NNUE_RESTRICT w_them = g_weights->out_w[bucket] + NNUE_HIDDEN_SIZE;
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) {
        sum += screlu(us[i]) * (int32_t)w_us[i] +
               screlu(them[i]) * (int32_t)w_them[i];
    }
    return nnue_finish(sum, bucket);
}
#endif /* NNUE_PAIRWISE */

#if defined(UNIVERSAL_BUILD)
typedef void (*nnue_acc_apply_fn)(int16_t *dst, const int16_t *src,
                                  const int16_t *const *adds, int n_add,
                                  const int16_t *const *subs, int n_sub);
typedef void (*nnue_acc_apply_finny_fn)(int16_t *NNUE_RESTRICT dst, int16_t *NNUE_RESTRICT cache,
                                        const int16_t *const *adds, int n_add,
                                        const int16_t *const *subs, int n_sub);
typedef void (*nnue_acc_1add_1sub_fn)(int16_t *NNUE_RESTRICT curr, const int16_t *NNUE_RESTRICT prev,
                                      const int16_t *NNUE_RESTRICT row_add, const int16_t *NNUE_RESTRICT row_sub);
typedef void (*nnue_acc_1add_2sub_fn)(int16_t *NNUE_RESTRICT curr, const int16_t *NNUE_RESTRICT prev,
                                      const int16_t *NNUE_RESTRICT row_add,
                                      const int16_t *NNUE_RESTRICT row_sub0, const int16_t *NNUE_RESTRICT row_sub1);
typedef int32_t (*nnue_acc_1add_1sub_fwd_fn)(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket);
typedef int32_t (*nnue_acc_1add_2sub_fwd_fn)(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket);
typedef int32_t (*nnue_forward_fn)(const int16_t *NNUE_RESTRICT us, const int16_t *NNUE_RESTRICT them, int bucket);

static nnue_acc_apply_fn        s_acc_apply        = nnue_acc_apply_scalar;
static nnue_acc_apply_finny_fn  s_acc_apply_finny  = nnue_acc_apply_finny_scalar;
static nnue_acc_1add_1sub_fn    s_acc_1add_1sub    = nnue_acc_1add_1sub_scalar;
static nnue_acc_1add_2sub_fn    s_acc_1add_2sub    = nnue_acc_1add_2sub_scalar;
static nnue_acc_1add_1sub_fwd_fn s_acc_1add_1sub_fwd = nnue_acc_1add_1sub_forward_scalar;
static nnue_acc_1add_2sub_fwd_fn s_acc_1add_2sub_fwd = nnue_acc_1add_2sub_forward_scalar;
static nnue_forward_fn          s_forward          = nnue_forward_scalar;
#endif

/* ── Dispatchers ─────────────────────────────────────────────────────────── */
static inline void nnue_acc_apply(int16_t *dst, const int16_t *src,
                                  const int16_t *const *adds, int n_add,
                                  const int16_t *const *subs, int n_sub) {
#if defined(UNIVERSAL_BUILD)
    s_acc_apply(dst, src, adds, n_add, subs, n_sub);
#elif defined(NNUE_USE_AVX512)
    nnue_acc_apply_avx512(dst, src, adds, n_add, subs, n_sub);
#elif defined(NNUE_USE_NEON)
    nnue_acc_apply_neon(dst, src, adds, n_add, subs, n_sub);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2()) { nnue_acc_apply_avx2(dst, src, adds, n_add, subs, n_sub); return; }
#endif
    nnue_acc_apply_scalar(dst, src, adds, n_add, subs, n_sub);
#endif
}

static inline void nnue_acc_apply_finny(int16_t *NNUE_RESTRICT dst, int16_t *NNUE_RESTRICT cache,
                                        const int16_t *const *adds, int n_add,
                                        const int16_t *const *subs, int n_sub) {
#if defined(UNIVERSAL_BUILD)
    s_acc_apply_finny(dst, cache, adds, n_add, subs, n_sub);
#elif defined(NNUE_USE_AVX512)
    nnue_acc_apply_finny_avx512(dst, cache, adds, n_add, subs, n_sub);
#elif defined(NNUE_USE_NEON)
    nnue_acc_apply_finny_neon(dst, cache, adds, n_add, subs, n_sub);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2()) { nnue_acc_apply_finny_avx2(dst, cache, adds, n_add, subs, n_sub); return; }
#endif
    nnue_acc_apply_finny_scalar(dst, cache, adds, n_add, subs, n_sub);
#endif
}

static inline void nnue_acc_1add_1sub(int16_t *NNUE_RESTRICT curr, const int16_t *NNUE_RESTRICT prev,
                                      const int16_t *NNUE_RESTRICT row_add, const int16_t *NNUE_RESTRICT row_sub) {
#if defined(UNIVERSAL_BUILD)
    s_acc_1add_1sub(curr, prev, row_add, row_sub);
#elif defined(NNUE_USE_AVX512)
    nnue_acc_1add_1sub_avx512(curr, prev, row_add, row_sub);
#elif defined(NNUE_USE_NEON)
    nnue_acc_1add_1sub_neon(curr, prev, row_add, row_sub);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2()) { nnue_acc_1add_1sub_avx2(curr, prev, row_add, row_sub); return; }
#endif
    nnue_acc_1add_1sub_scalar(curr, prev, row_add, row_sub);
#endif
}

static inline void nnue_acc_1add_2sub(int16_t *NNUE_RESTRICT curr, const int16_t *NNUE_RESTRICT prev,
                                      const int16_t *NNUE_RESTRICT row_add,
                                      const int16_t *NNUE_RESTRICT row_sub0, const int16_t *NNUE_RESTRICT row_sub1) {
#if defined(UNIVERSAL_BUILD)
    s_acc_1add_2sub(curr, prev, row_add, row_sub0, row_sub1);
#elif defined(NNUE_USE_AVX512)
    nnue_acc_1add_2sub_avx512(curr, prev, row_add, row_sub0, row_sub1);
#elif defined(NNUE_USE_NEON)
    nnue_acc_1add_2sub_neon(curr, prev, row_add, row_sub0, row_sub1);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2()) { nnue_acc_1add_2sub_avx2(curr, prev, row_add, row_sub0, row_sub1); return; }
#endif
    nnue_acc_1add_2sub_scalar(curr, prev, row_add, row_sub0, row_sub1);
#endif
}

static inline int32_t nnue_acc_1add_1sub_forward(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
#if defined(UNIVERSAL_BUILD)
    return s_acc_1add_1sub_fwd(curr_us, prev_us, add_us, sub_us,
                               curr_them, prev_them, add_them, sub_them, bucket);
#elif defined(NNUE_USE_AVX512)
    return nnue_acc_1add_1sub_forward_avx512(curr_us, prev_us, add_us, sub_us,
                                             curr_them, prev_them, add_them, sub_them, bucket);
#elif defined(NNUE_USE_NEON)
    return nnue_acc_1add_1sub_forward_neon(curr_us, prev_us, add_us, sub_us,
                                           curr_them, prev_them, add_them, sub_them, bucket);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2())
        return nnue_acc_1add_1sub_forward_avx2(curr_us, prev_us, add_us, sub_us,
                                               curr_them, prev_them, add_them, sub_them, bucket);
#endif
    return nnue_acc_1add_1sub_forward_scalar(curr_us, prev_us, add_us, sub_us,
                                             curr_them, prev_them, add_them, sub_them, bucket);
#endif
}

static inline int32_t nnue_acc_1add_2sub_forward(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
#if defined(UNIVERSAL_BUILD)
    return s_acc_1add_2sub_fwd(curr_us, prev_us, add_us, sub0_us, sub1_us,
                               curr_them, prev_them, add_them, sub0_them, sub1_them, bucket);
#elif defined(NNUE_USE_AVX512)
    return nnue_acc_1add_2sub_forward_avx512(curr_us, prev_us, add_us, sub0_us, sub1_us,
                                             curr_them, prev_them, add_them, sub0_them, sub1_them, bucket);
#elif defined(NNUE_USE_NEON)
    return nnue_acc_1add_2sub_forward_neon(curr_us, prev_us, add_us, sub0_us, sub1_us,
                                           curr_them, prev_them, add_them, sub0_them, sub1_them, bucket);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2())
        return nnue_acc_1add_2sub_forward_avx2(curr_us, prev_us, add_us, sub0_us, sub1_us,
                                               curr_them, prev_them, add_them, sub0_them, sub1_them, bucket);
#endif
    return nnue_acc_1add_2sub_forward_scalar(curr_us, prev_us, add_us, sub0_us, sub1_us,
                                             curr_them, prev_them, add_them, sub0_them, sub1_them, bucket);
#endif
}

static inline int32_t nnue_forward(const int16_t *NNUE_RESTRICT us,
                                   const int16_t *NNUE_RESTRICT them, int bucket) {
#if defined(UNIVERSAL_BUILD)
    return s_forward(us, them, bucket);
#elif defined(NNUE_USE_AVX512)
    return g_out_needs_exact ? nnue_forward_exact_avx512(us, them, bucket)
                             : nnue_forward_avx512(us, them, bucket);
#elif defined(NNUE_USE_NEON)
    return g_out_needs_exact ? nnue_forward_exact_neon(us, them, bucket)
                             : nnue_forward_neon(us, them, bucket);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2())
        return g_out_needs_exact ? nnue_forward_exact_avx2(us, them, bucket)
                                 : nnue_forward_avx2(us, them, bucket);
#endif
    return nnue_forward_scalar(us, them, bucket);
#endif
}

/* ── Perspective Refresh (Finny Table Cache + Fresh Fallback) ────────────── */
static void nnue_refresh_perspective_fresh(const S_BOARD *pos, int us, int16_t *acc,
                                           uint8_t *out_flip, uint8_t *out_bkt) {
    const int16_t *rows[64];
    int n = 0;
    uint8_t flip, bkt;
    nnue_king_state(pos, us, &flip, &bkt);
    if (out_flip) *out_flip = flip;
    if (out_bkt)  *out_bkt  = bkt;
    U64 pieces = pos->byTypeBB[ALL_PIECES];
    while (pieces) {
        int sq = poplsb(&pieces);
        int p = pos->pieces[sq];
        rows[n++] = nnue_ft_row(us, p, sq, flip, bkt);
    }
    nnue_acc_apply(acc, g_weights->ft_b, rows, n, NULL, 0);
}

static void nnue_refresh_both_fresh(const S_BOARD *pos, int16_t *acc_w, int16_t *acc_b,
                                    uint8_t *flip_w, uint8_t *flip_b,
                                    uint8_t *bkt_w, uint8_t *bkt_b) {
    const int16_t *rows_w[64];
    const int16_t *rows_b[64];
    int n = 0;
    uint8_t fw, fb, bw, bb;
    nnue_king_state(pos, WHITE, &fw, &bw);
    nnue_king_state(pos, BLACK, &fb, &bb);
    if (flip_w) *flip_w = fw;
    if (flip_b) *flip_b = fb;
    if (bkt_w)  *bkt_w  = bw;
    if (bkt_b)  *bkt_b  = bb;
    U64 pieces = pos->byTypeBB[ALL_PIECES];
    while (pieces) {
        int sq = poplsb(&pieces);
        int p = pos->pieces[sq];
        rows_w[n] = nnue_ft_row(WHITE, p, sq, fw, bw);
        rows_b[n] = nnue_ft_row(BLACK, p, sq, fb, bb);
        n++;
    }
    nnue_acc_apply(acc_w, g_weights->ft_b, rows_w, n, NULL, 0);
    nnue_acc_apply(acc_b, g_weights->ft_b, rows_b, n, NULL, 0);
}

#if !NNUE_THREATS
static void nnue_refresh_perspective(S_BOARD *pos, int us, int16_t *acc,
                                     uint8_t *out_flip, uint8_t *out_bkt) {
    if (!pos->search) {
        nnue_refresh_perspective_fresh(pos, us, acc, out_flip, out_bkt);
        return;
    }

    uint8_t flip, bkt;
    nnue_king_state(pos, us, &flip, &bkt);
    if (out_flip) *out_flip = flip;
    if (out_bkt)  *out_bkt  = bkt;

    NNUE_CacheEntry *e = &pos->search->nnue_cache[us][flip != 0][bkt];
    if (e->gen != g_nnue_cache_gen) {
        memcpy(e->acc, g_weights->ft_b, NNUE_HIDDEN_SIZE * sizeof(int16_t));
        memset(e->pieceBB, 0, sizeof(e->pieceBB));
        e->gen = g_nnue_cache_gen;
    }

    const int16_t *adds[32];
    const int16_t *subs[32];
    int na_total = 0, ns_total = 0;

    for (int c = WHITE; c <= BLACK; c++) {
        U64 color_bb = pos->byColorBB[c];
        for (int pt = PAWN; pt <= KING; pt++) {
            U64 cur  = color_bb & pos->byTypeBB[pt];
            U64 prev = e->pieceBB[c][pt];
            if (cur == prev) continue;

            int p = (c == WHITE) ? pt : (pt + 8);
            U64 added   = cur & ~prev;
            U64 removed = prev & ~cur;
            while (added) {
                int sq = poplsb(&added);
                adds[na_total++] = nnue_ft_row(us, p, sq, flip, bkt);
            }
            while (removed) {
                int sq = poplsb(&removed);
                subs[ns_total++] = nnue_ft_row(us, p, sq, flip, bkt);
            }
            e->pieceBB[c][pt] = cur;
        }
    }

    if (na_total == 0 && ns_total == 0) {
        memcpy(acc, e->acc, NNUE_HIDDEN_SIZE * sizeof(int16_t));
    } else {
        nnue_acc_apply_finny(acc, e->acc, adds, na_total, subs, ns_total);
    }
}

static void nnue_refresh_both(S_BOARD *pos, int16_t *acc_w, int16_t *acc_b,
                              uint8_t *flip_w, uint8_t *flip_b,
                              uint8_t *bkt_w, uint8_t *bkt_b) {
    if (!pos->search) {
        nnue_refresh_both_fresh(pos, acc_w, acc_b, flip_w, flip_b, bkt_w, bkt_b);
        return;
    }
    nnue_refresh_perspective(pos, WHITE, acc_w, flip_w, bkt_w);
    nnue_refresh_perspective(pos, BLACK, acc_b, flip_b, bkt_b);
}
#endif

void nnue_refresh_accumulator(S_BOARD *pos) {
    if (!nnue_loaded || !pos->search) return;
    int ply = pos->ply;
    /* Plies outside the stack are evaluated fresh by nnue_eval; writing them
     * into the last slot (as before) could leave a wrong accumulator marked
     * as computed for the position that really lives at MAXDEPTH - 1. */
    if (ply < 0 || ply >= MAXDEPTH) return;
    if (ply == 0) pos->search->accIdx[0] = 0;
    NNUE_Accumulator *acc = &pos->search->nnue_accumulators[pos->search->accIdx[ply]];
#if NNUE_THREATS
    /* recomputed on first use; nothing older than this ply may be reused */
    for (int p = 0; p <= ply; p++) {
        NNUE_Accumulator *x = &pos->search->nnue_accumulators[pos->search->accIdx[p]];
        x->computed[WHITE] = x->computed[BLACK] = 0;
    }
    (void)acc;
    return;
#else
    nnue_refresh_both(pos,
                      acc->accumulation[WHITE],
                      acc->accumulation[BLACK],
                      &acc->flip[WHITE],
                      &acc->flip[BLACK],
                      &acc->bucket[WHITE],
                      &acc->bucket[BLACK]);
    acc->computed[WHITE] = 1;
    acc->computed[BLACK] = 1;
#endif
}

/* ── Incremental Move Step ───────────────────────────────────────────────── */
static void nnue_update_accumulator_step(int us, int flip, int bkt,
                                         const int16_t *prev_acc,
                                         int16_t *curr_acc,
                                         const DirtyPiece *dp) {
    if (dp->remove_count == 1 && dp->add_count == 1) {
        nnue_acc_1add_1sub(curr_acc, prev_acc,
                           nnue_ft_row(us, dp->piece_add[0], dp->to[0], flip, bkt),
                           nnue_ft_row(us, dp->piece_remove[0], dp->from[0], flip, bkt));
        return;
    }
    if (dp->remove_count == 2 && dp->add_count == 1) {
        nnue_acc_1add_2sub(curr_acc, prev_acc,
                           nnue_ft_row(us, dp->piece_add[0], dp->to[0], flip, bkt),
                           nnue_ft_row(us, dp->piece_remove[0], dp->from[0], flip, bkt),
                           nnue_ft_row(us, dp->piece_remove[1], dp->from[1], flip, bkt));
        return;
    }
    if (dp->remove_count == 0 && dp->add_count == 0) {
        memcpy(curr_acc, prev_acc, NNUE_HIDDEN_SIZE * sizeof(int16_t));
        return;
    }

    /* Castling (2/2) and any other count: one tiled pass per group of up to 4 adds / 4 subs. */
    const int16_t *adds[4], *subs[4];
    const int16_t *src = prev_acc;
    int a = 0, r = 0;
    do {
        int na = 0, nr = 0;
        while (a < dp->add_count && na < 4) {
            adds[na++] = nnue_ft_row(us, dp->piece_add[a], dp->to[a], flip, bkt);
            a++;
        }
        while (r < dp->remove_count && nr < 4) {
            subs[nr++] = nnue_ft_row(us, dp->piece_remove[r], dp->from[r], flip, bkt);
            r++;
        }
        nnue_acc_apply(curr_acc, src, adds, na, subs, nr);
        src = curr_acc;
    } while (a < dp->add_count || r < dp->remove_count);
}

static void nnue_update_accumulator_step_both(int flip_w, int bkt_w,
                                              int flip_b, int bkt_b,
                                              const int16_t *prev_w, int16_t *curr_w,
                                              const int16_t *prev_b, int16_t *curr_b,
                                              const DirtyPiece *dp) {
    if (dp->remove_count == 1 && dp->add_count == 1) {
        nnue_acc_1add_1sub(curr_w, prev_w,
                           nnue_ft_row(WHITE, dp->piece_add[0], dp->to[0], flip_w, bkt_w),
                           nnue_ft_row(WHITE, dp->piece_remove[0], dp->from[0], flip_w, bkt_w));
        nnue_acc_1add_1sub(curr_b, prev_b,
                           nnue_ft_row(BLACK, dp->piece_add[0], dp->to[0], flip_b, bkt_b),
                           nnue_ft_row(BLACK, dp->piece_remove[0], dp->from[0], flip_b, bkt_b));
        return;
    }
    if (dp->remove_count == 2 && dp->add_count == 1) {
        nnue_acc_1add_2sub(curr_w, prev_w,
                           nnue_ft_row(WHITE, dp->piece_add[0], dp->to[0], flip_w, bkt_w),
                           nnue_ft_row(WHITE, dp->piece_remove[0], dp->from[0], flip_w, bkt_w),
                           nnue_ft_row(WHITE, dp->piece_remove[1], dp->from[1], flip_w, bkt_w));
        nnue_acc_1add_2sub(curr_b, prev_b,
                           nnue_ft_row(BLACK, dp->piece_add[0], dp->to[0], flip_b, bkt_b),
                           nnue_ft_row(BLACK, dp->piece_remove[0], dp->from[0], flip_b, bkt_b),
                           nnue_ft_row(BLACK, dp->piece_remove[1], dp->from[1], flip_b, bkt_b));
        return;
    }
    if (dp->remove_count == 0 && dp->add_count == 0) {
        memcpy(curr_w, prev_w, NNUE_HIDDEN_SIZE * sizeof(int16_t));
        memcpy(curr_b, prev_b, NNUE_HIDDEN_SIZE * sizeof(int16_t));
        return;
    }

    nnue_update_accumulator_step(WHITE, flip_w, bkt_w, prev_w, curr_w, dp);
    nnue_update_accumulator_step(BLACK, flip_b, bkt_b, prev_b, curr_b, dp);
}

#if !NNUE_THREATS
static inline void nnue_trace_mirror_refresh(S_BOARD *pos) {
#ifdef TRACE
    if (COUNTBIT(pos->byTypeBB[ALL_PIECES]) > 12) {
        TRACE_INC(pos, nnue_refresh_mg);
    } else {
        TRACE_INC(pos, nnue_refresh_eg);
    }
#else
    (void)pos;
#endif
}

/* ── Lazy Accumulator Multi-Ply Traversal ────────────────────────────────── */
static void nnue_update_accumulators_to_ply(S_BOARD *pos, int target_ply) {
    NNUE_Accumulator *accs = pos->search->nnue_accumulators;
    const uint8_t *accIdx = pos->search->accIdx;
    NNUE_Accumulator *target_acc = &accs[accIdx[target_ply]];
    if (target_acc->computed[WHITE] && target_acc->computed[BLACK]) {
        return;
    }

    int ancestor[COLOR_NB]     = { -1, -1 };
    int need_update[COLOR_NB]  = { !target_acc->computed[WHITE], !target_acc->computed[BLACK] };
    int need_refresh[COLOR_NB] = { 0, 0 };
    int crossed[COLOR_NB]      = { 0, 0 };

    for (int c = WHITE; c <= BLACK; c++) {
        if (!need_update[c]) continue;
        for (int p = target_ply; p > 0; p--) {
            if (accIdx[p] == accIdx[p - 1]) continue; /* null move: aliased slot */
#if NNUE_MIRROR || (NNUE_KING_BUCKETS > 1)
            if (pos->search->dirtyPieces[p].refresh[c]) {
                crossed[c] = 1;
                break;
            }
#endif
            if (accs[accIdx[p - 1]].computed[c]) {
                ancestor[c] = p - 1;
                break;
            }
        }
        if (crossed[c] || ancestor[c] < 0 || (target_ply - ancestor[c] > NNUE_REFRESH_THRESHOLD)) {
            need_refresh[c] = 1;
        }
    }

    /* Both perspectives need a refresh at target_ply */
    if (need_update[WHITE] && need_update[BLACK] && need_refresh[WHITE] && need_refresh[BLACK]) {
        if (crossed[WHITE]) nnue_trace_mirror_refresh(pos);
        if (crossed[BLACK]) nnue_trace_mirror_refresh(pos);
        nnue_refresh_both(pos,
                          target_acc->accumulation[WHITE],
                          target_acc->accumulation[BLACK],
                          &target_acc->flip[WHITE],
                          &target_acc->flip[BLACK],
                          &target_acc->bucket[WHITE],
                          &target_acc->bucket[BLACK]);
        target_acc->computed[WHITE] = 1;
        target_acc->computed[BLACK] = 1;
        return;
    }

    /* Fast path: both perspectives can be incrementally updated from the same ancestor */
    if (need_update[WHITE] && need_update[BLACK] &&
        !need_refresh[WHITE] && !need_refresh[BLACK] &&
        ancestor[WHITE] == ancestor[BLACK]) {
        NNUE_Accumulator *anc_acc = &accs[accIdx[ancestor[WHITE]]];
        uint8_t fw = anc_acc->flip[WHITE];
        uint8_t fb = anc_acc->flip[BLACK];
        uint8_t bw = anc_acc->bucket[WHITE];
        uint8_t bb = anc_acc->bucket[BLACK];
        for (int step = ancestor[WHITE] + 1; step <= target_ply; step++) {
            if (accIdx[step] == accIdx[step - 1]) continue; /* null move: already aliased */
            NNUE_Accumulator *prev_acc = &accs[accIdx[step - 1]];
            NNUE_Accumulator *step_acc = &accs[accIdx[step]];
            if (!step_acc->computed[WHITE] && !step_acc->computed[BLACK]) {
                nnue_update_accumulator_step_both(
                    fw, bw, fb, bb,
                    prev_acc->accumulation[WHITE],
                    step_acc->accumulation[WHITE],
                    prev_acc->accumulation[BLACK],
                    step_acc->accumulation[BLACK],
                    &pos->search->dirtyPieces[step]);
                step_acc->flip[WHITE]   = fw;
                step_acc->flip[BLACK]   = fb;
                step_acc->bucket[WHITE] = bw;
                step_acc->bucket[BLACK] = bb;
                step_acc->computed[WHITE] = 1;
                step_acc->computed[BLACK] = 1;
            } else {
                if (!step_acc->computed[WHITE]) {
                    nnue_update_accumulator_step(WHITE, fw, bw,
                                                 prev_acc->accumulation[WHITE],
                                                 step_acc->accumulation[WHITE],
                                                 &pos->search->dirtyPieces[step]);
                    step_acc->flip[WHITE]   = fw;
                    step_acc->bucket[WHITE] = bw;
                    step_acc->computed[WHITE] = 1;
                }
                if (!step_acc->computed[BLACK]) {
                    nnue_update_accumulator_step(BLACK, fb, bb,
                                                 prev_acc->accumulation[BLACK],
                                                 step_acc->accumulation[BLACK],
                                                 &pos->search->dirtyPieces[step]);
                    step_acc->flip[BLACK]   = fb;
                    step_acc->bucket[BLACK] = bb;
                    step_acc->computed[BLACK] = 1;
                }
            }
        }
        return;
    }

    /* Per-perspective path (when one perspective crossed a boundary or ancestors differ) */
    for (int c = WHITE; c <= BLACK; c++) {
        if (!need_update[c]) continue;
        if (need_refresh[c]) {
            if (crossed[c]) nnue_trace_mirror_refresh(pos);
            nnue_refresh_perspective(pos, c,
                                     target_acc->accumulation[c],
                                     &target_acc->flip[c],
                                     &target_acc->bucket[c]);
            target_acc->computed[c] = 1;
        } else {
            NNUE_Accumulator *anc_acc = &accs[accIdx[ancestor[c]]];
            uint8_t fc = anc_acc->flip[c];
            uint8_t bc = anc_acc->bucket[c];
            for (int step = ancestor[c] + 1; step <= target_ply; step++) {
                if (accIdx[step] == accIdx[step - 1]) continue;
                NNUE_Accumulator *prev_acc = &accs[accIdx[step - 1]];
                NNUE_Accumulator *step_acc = &accs[accIdx[step]];
                if (!step_acc->computed[c]) {
                    nnue_update_accumulator_step(c, fc, bc,
                                                 prev_acc->accumulation[c],
                                                 step_acc->accumulation[c],
                                                 &pos->search->dirtyPieces[step]);
                    step_acc->flip[c]   = fc;
                    step_acc->bucket[c] = bc;
                    step_acc->computed[c] = 1;
                }
            }
        }
    }
}
#endif

#if NNUE_THREATS
#include "attacks.h"

/* Squares attacked by each piece type of one side: out[0..5] = P N B R Q K */
static inline void nnue_side_attacks(const S_BOARD *pos, int c, U64 occ, U64 out[6]) {
    const U64 own = pos->byColorBB[c];
    U64 b = own & pos->byTypeBB[PAWN];
    out[0] = (c == WHITE)
           ? (((b & ~0x0101010101010101ULL) << 7) | ((b & ~0x8080808080808080ULL) << 9))
           : (((b & ~0x0101010101010101ULL) >> 9) | ((b & ~0x8080808080808080ULL) >> 7));
    out[1] = out[2] = out[3] = out[4] = 0;
    for (b = own & pos->byTypeBB[KNIGHT]; b; b &= b - 1) out[1] |= knight_attacks[LSBINDEX(b)];
    for (b = own & pos->byTypeBB[BISHOP]; b; b &= b - 1) out[2] |= get_bishop_attacks(LSBINDEX(b), occ);
    for (b = own & pos->byTypeBB[ROOK];   b; b &= b - 1) out[3] |= get_rook_attacks(LSBINDEX(b), occ);
    for (b = own & pos->byTypeBB[QUEEN];  b; b &= b - 1) out[4] |= get_queen_attacks(LSBINDEX(b), occ);
    b = own & pos->byTypeBB[KING];
    out[5] = b ? king_attacks[LSBINDEX(b)] : 0;
}

#if defined(NNUE_USE_NEON)
/* Attack maps of both sides at once (lane 0 white, lane 1 black) without loops over
 * pieces: Kogge-Stone fills for sliders, shifts for the rest. */
#define NNUE_SH(x, d)  ((d) > 0 ? vshlq_n_u64(x, (d) > 0 ? (d) : 1) : vshrq_n_u64(x, (d) < 0 ? -(d) : 1))
#define NNUE_FILL_DIR(d, wrap, s1, o1, s2, o2) do {                                   \
        const uint64x2_t nw = vdupq_n_u64(wrap);                                       \
        const uint64x2_t e1 = vandq_u64(empty, nw);                                    \
        const uint64x2_t e2 = vandq_u64(e1, NNUE_SH(e1, d));                           \
        const uint64x2_t e4 = vandq_u64(e2, NNUE_SH(e2, 2 * (d)));                     \
        uint64x2_t g = (s1), h = (s2);                                                 \
        g = vorrq_u64(g, vandq_u64(e1, NNUE_SH(g, d)));                                \
        h = vorrq_u64(h, vandq_u64(e1, NNUE_SH(h, d)));                                \
        g = vorrq_u64(g, vandq_u64(e2, NNUE_SH(g, 2 * (d))));                          \
        h = vorrq_u64(h, vandq_u64(e2, NNUE_SH(h, 2 * (d))));                          \
        g = vorrq_u64(g, vandq_u64(e4, NNUE_SH(g, 4 * (d))));                          \
        h = vorrq_u64(h, vandq_u64(e4, NNUE_SH(h, 4 * (d))));                          \
        o1 = vorrq_u64(o1, vandq_u64(NNUE_SH(g, d), nw));                              \
        o2 = vorrq_u64(o2, vandq_u64(NNUE_SH(h, d), nw));                              \
    } while (0)

/* a[0..5][side] = squares attacked by that side's P N B R Q K */
static inline void nnue_all_attacks(const S_BOARD *pos, U64 at[6][2]) {
    const U64 NA = ~0x0101010101010101ULL, NH = ~0x8080808080808080ULL;
    const U64 NAB = ~0x0303030303030303ULL, NGH = ~0xC0C0C0C0C0C0C0C0ULL;
    const U64 *t = pos->byTypeBB;
    const uint64x2_t own = vld1q_u64((const uint64_t *)pos->byColorBB);
    const uint64x2_t empty = vdupq_n_u64(~t[ALL_PIECES]);
#define NNUE_OWN(pt) vandq_u64(own, vdupq_n_u64(t[pt]))
    const uint64x2_t bi = NNUE_OWN(BISHOP), ro = NNUE_OWN(ROOK), qu = NNUE_OWN(QUEEN);
    const uint64x2_t kn = NNUE_OWN(KNIGHT), ki = NNUE_OWN(KING);
#undef NNUE_OWN
    uint64x2_t mo = vdupq_n_u64(0), rk = mo, qo = mo;
    NNUE_FILL_DIR( 9, NA, bi, mo, qu, qo);
    NNUE_FILL_DIR( 7, NH, bi, mo, qu, qo);
    NNUE_FILL_DIR(-9, NH, bi, mo, qu, qo);
    NNUE_FILL_DIR(-7, NA, bi, mo, qu, qo);
    NNUE_FILL_DIR( 8, ~0ULL, ro, rk, qu, qo);
    NNUE_FILL_DIR(-8, ~0ULL, ro, rk, qu, qo);
    NNUE_FILL_DIR( 1, NA, ro, rk, qu, qo);
    NNUE_FILL_DIR(-1, NH, ro, rk, qu, qo);
#define NNUE_AND(x, c) vandq_u64(x, vdupq_n_u64(c))
    uint64x2_t a = NNUE_AND(vorrq_u64(vshlq_n_u64(kn, 17), vshrq_n_u64(kn, 15)), NA);
    uint64x2_t b = NNUE_AND(vorrq_u64(vshlq_n_u64(kn, 15), vshrq_n_u64(kn, 17)), NH);
    uint64x2_t c = NNUE_AND(vorrq_u64(vshlq_n_u64(kn, 10), vshrq_n_u64(kn, 6)), NAB);
    uint64x2_t d = NNUE_AND(vorrq_u64(vshlq_n_u64(kn, 6), vshrq_n_u64(kn, 10)), NGH);
    const uint64x2_t no = vorrq_u64(vorrq_u64(a, b), vorrq_u64(c, d));
    uint64x2_t k = vorrq_u64(ki, vorrq_u64(NNUE_AND(vshlq_n_u64(ki, 1), NA), NNUE_AND(vshrq_n_u64(ki, 1), NH)));
    k = vbicq_u64(vorrq_u64(k, vorrq_u64(vshlq_n_u64(k, 8), vshrq_n_u64(k, 8))), ki);
#undef NNUE_AND
    vst1q_u64((uint64_t *)at[1], no);
    vst1q_u64((uint64_t *)at[2], mo);
    vst1q_u64((uint64_t *)at[3], rk);
    vst1q_u64((uint64_t *)at[4], qo);
    vst1q_u64((uint64_t *)at[5], k);
    const U64 wp = pos->byColorBB[WHITE] & t[PAWN], bp = pos->byColorBB[BLACK] & t[PAWN];
    at[0][WHITE] = ((wp & NA) << 7) | ((wp & NH) << 9);
    at[0][BLACK] = ((bp & NA) >> 9) | ((bp & NH) >> 7);
}
#else
static inline void nnue_all_attacks_table(const S_BOARD *pos, U64 at[6][2]) {
    for (int c = WHITE; c <= BLACK; c++) {
        U64 x[6];
        nnue_side_attacks(pos, c, pos->byTypeBB[ALL_PIECES], x);
        for (int i = 0; i < 6; i++) at[i][c] = x[i];
    }
}

#if defined(NNUE_USE_AVX512) || defined(NNUE_HAVE_AVX2_DISPATCH)
#define NNUE_X86_THREATS 1      /* vector threat kernels are compiled in */
#define NNUE_ALWAYS_INLINE inline __attribute__((always_inline))

#define NNUE_A_FILE ~0x0101010101010101ULL     /* all squares except the a-file */
#define NNUE_H_FILE ~0x8080808080808080ULL     /* all squares except the h-file */

/* Pawns, knights and kings of both sides (lane 0 white, lane 1 black), SSE2 only */
static NNUE_ALWAYS_INLINE void nnue_step_attacks_x86(const S_BOARD *pos, U64 at[6][2]) {
    const U64 *t = pos->byTypeBB;
    const __m128i own = _mm_loadu_si128((const __m128i *)pos->byColorBB);
    const __m128i kn = _mm_and_si128(own, _mm_set1_epi64x((long long)t[KNIGHT]));
    const __m128i ki = _mm_and_si128(own, _mm_set1_epi64x((long long)t[KING]));
#define NNUE_AND(x, c) _mm_and_si128(x, _mm_set1_epi64x((long long)(c)))
#define NNUE_LR(x, l, r) _mm_or_si128(_mm_slli_epi64(x, l), _mm_srli_epi64(x, r))
    const __m128i no = _mm_or_si128(
        _mm_or_si128(NNUE_AND(NNUE_LR(kn, 17, 15), NNUE_A_FILE), NNUE_AND(NNUE_LR(kn, 15, 17), NNUE_H_FILE)),
        _mm_or_si128(NNUE_AND(NNUE_LR(kn, 10, 6), ~0x0303030303030303ULL), NNUE_AND(NNUE_LR(kn, 6, 10), ~0xC0C0C0C0C0C0C0C0ULL)));
    __m128i k = _mm_or_si128(ki, _mm_or_si128(NNUE_AND(_mm_slli_epi64(ki, 1), NNUE_A_FILE), NNUE_AND(_mm_srli_epi64(ki, 1), NNUE_H_FILE)));
    k = _mm_andnot_si128(ki, _mm_or_si128(k, NNUE_LR(k, 8, 8)));
#undef NNUE_LR
#undef NNUE_AND
    _mm_storeu_si128((__m128i *)at[1], no);
    _mm_storeu_si128((__m128i *)at[5], k);
    const U64 wp = pos->byColorBB[WHITE] & t[PAWN], bp = pos->byColorBB[BLACK] & t[PAWN];
    at[0][WHITE] = ((wp & NNUE_A_FILE) << 7) | ((wp & NNUE_H_FILE) << 9);
    at[0][BLACK] = ((bp & NNUE_A_FILE) >> 9) | ((bp & NNUE_H_FILE) >> 7);
}

#if defined(NNUE_HAVE_AVX2_DISPATCH)
/* One direction of a Kogge-Stone fill. Lanes: white and black bishops (or rooks), then
 * white and black queens. */
#define NNUE_SH(x, d)  ((d) > 0 ? _mm256_slli_epi64(x, (d) > 0 ? (d) : 0) : _mm256_srli_epi64(x, (d) < 0 ? -(d) : 0))
#define NNUE_FILL_DIR(d, wrap, s, o) do {                                              \
        const __m256i nw = _mm256_set1_epi64x((long long)(wrap));                      \
        const __m256i e1 = _mm256_and_si256(empty, nw);                                \
        const __m256i e2 = _mm256_and_si256(e1, NNUE_SH(e1, d));                       \
        const __m256i e4 = _mm256_and_si256(e2, NNUE_SH(e2, 2 * (d)));                 \
        __m256i g = (s);                                                               \
        g = _mm256_or_si256(g, _mm256_and_si256(e1, NNUE_SH(g, d)));                   \
        g = _mm256_or_si256(g, _mm256_and_si256(e2, NNUE_SH(g, 2 * (d))));             \
        g = _mm256_or_si256(g, _mm256_and_si256(e4, NNUE_SH(g, 4 * (d))));             \
        o = _mm256_or_si256(o, _mm256_and_si256(NNUE_SH(g, d), nw));                   \
    } while (0)

NNUE_AVX2_FN
static inline void nnue_all_attacks_avx2(const S_BOARD *pos, U64 at[6][2]) {
    const U64 *t = pos->byTypeBB;
    const long long q = (long long)t[QUEEN], b = (long long)t[BISHOP], r = (long long)t[ROOK];
    const __m256i own = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)pos->byColorBB));
    const __m256i empty = _mm256_set1_epi64x((long long)~t[ALL_PIECES]);
    const __m256i bq = _mm256_and_si256(own, _mm256_set_epi64x(q, q, b, b));
    const __m256i rq = _mm256_and_si256(own, _mm256_set_epi64x(q, q, r, r));
    __m256i dg = _mm256_setzero_si256(), ln = dg;
    NNUE_FILL_DIR( 9, NNUE_A_FILE, bq, dg);
    NNUE_FILL_DIR( 7, NNUE_H_FILE, bq, dg);
    NNUE_FILL_DIR(-9, NNUE_H_FILE, bq, dg);
    NNUE_FILL_DIR(-7, NNUE_A_FILE, bq, dg);
    NNUE_FILL_DIR( 8, ~0ULL, rq, ln);
    NNUE_FILL_DIR(-8, ~0ULL, rq, ln);
    NNUE_FILL_DIR( 1, NNUE_A_FILE, rq, ln);
    NNUE_FILL_DIR(-1, NNUE_H_FILE, rq, ln);
    _mm_storeu_si128((__m128i *)at[2], _mm256_castsi256_si128(dg));
    _mm_storeu_si128((__m128i *)at[3], _mm256_castsi256_si128(ln));
    _mm_storeu_si128((__m128i *)at[4], _mm256_extracti128_si256(_mm256_or_si256(dg, ln), 1));
    nnue_step_attacks_x86(pos, at);
}
#undef NNUE_FILL_DIR
#undef NNUE_SH
#endif /* NNUE_HAVE_AVX2_DISPATCH */

#if defined(NNUE_USE_AVX512)
/* Two directions of the same fill at once (d1 in the lower four lanes, d2 in the upper).
 * Shifts are rotations; the masks remove squares that wrap around any edge. */
NNUE_AVX512_FN
static NNUE_ALWAYS_INLINE __m512i nnue_fill2_avx512(__m512i s, __m512i empty, long long d1, U64 m1, long long d2, U64 m2) {
#define NNUE_PAIR(x, y) _mm512_set_epi64(y, y, y, y, x, x, x, x)
#define NNUE_OR_AND(a, b, c) _mm512_ternarylogic_epi64(a, b, c, 0xF8)     /* a | (b & c) */
    const __m512i r1 = NNUE_PAIR(d1 & 63, d2 & 63), r2 = NNUE_PAIR(2 * d1 & 63, 2 * d2 & 63), r4 = NNUE_PAIR(4 * d1 & 63, 4 * d2 & 63);
    const __m512i ok = NNUE_PAIR((long long)m1, (long long)m2);
    const __m512i e1 = _mm512_and_si512(empty, ok);
    const __m512i e2 = _mm512_and_si512(e1, _mm512_rolv_epi64(e1, r1));
    const __m512i e4 = _mm512_and_si512(e2, _mm512_rolv_epi64(e2, r2));
    s = NNUE_OR_AND(s, e1, _mm512_rolv_epi64(s, r1));
    s = NNUE_OR_AND(s, e2, _mm512_rolv_epi64(s, r2));
    s = NNUE_OR_AND(s, e4, _mm512_rolv_epi64(s, r4));
    return _mm512_and_si512(_mm512_rolv_epi64(s, r1), ok);
#undef NNUE_OR_AND
#undef NNUE_PAIR
}

NNUE_AVX512_FN
static inline void nnue_all_attacks_avx512(const S_BOARD *pos, U64 at[6][2]) {
    const U64 R1 = ~0xFFULL, R8 = ~0xFF00000000000000ULL;     /* all squares except rank 1 / rank 8 */
    const U64 *t = pos->byTypeBB;
    const long long q = (long long)t[QUEEN], b = (long long)t[BISHOP], r = (long long)t[ROOK];
    const __m512i own = _mm512_broadcast_i64x2(_mm_loadu_si128((const __m128i *)pos->byColorBB));
    const __m512i empty = _mm512_set1_epi64((long long)~t[ALL_PIECES]);
    const __m512i bq = _mm512_and_si512(own, _mm512_set_epi64(q, q, b, b, q, q, b, b));
    const __m512i rq = _mm512_and_si512(own, _mm512_set_epi64(q, q, r, r, q, q, r, r));
    const __m512i d = _mm512_or_si512(nnue_fill2_avx512(bq, empty,  9, NNUE_A_FILE & R1,  7, NNUE_H_FILE & R1),
                                      nnue_fill2_avx512(bq, empty, -9, NNUE_H_FILE & R8, -7, NNUE_A_FILE & R8));
    const __m512i l = _mm512_or_si512(nnue_fill2_avx512(rq, empty,  8, R1, -8, R8),
                                      nnue_fill2_avx512(rq, empty,  1, NNUE_A_FILE, -1, NNUE_H_FILE));
    const __m256i dg = _mm256_or_si256(_mm512_castsi512_si256(d), _mm512_extracti64x4_epi64(d, 1));
    const __m256i ln = _mm256_or_si256(_mm512_castsi512_si256(l), _mm512_extracti64x4_epi64(l, 1));
    _mm_storeu_si128((__m128i *)at[2], _mm256_castsi256_si128(dg));
    _mm_storeu_si128((__m128i *)at[3], _mm256_castsi256_si128(ln));
    _mm_storeu_si128((__m128i *)at[4], _mm256_extracti128_si256(_mm256_or_si256(dg, ln), 1));
    nnue_step_attacks_x86(pos, at);
}
#endif /* NNUE_USE_AVX512 */
#undef NNUE_A_FILE
#undef NNUE_H_FILE
#endif /* AVX-512 or AVX2 */

#if defined(UNIVERSAL_BUILD)
static void (*s_all_attacks)(const S_BOARD *pos, U64 at[6][2]) = nnue_all_attacks_table;
#endif
static inline void nnue_all_attacks(const S_BOARD *pos, U64 at[6][2]) {
#if defined(UNIVERSAL_BUILD)
    s_all_attacks(pos, at);
#elif defined(NNUE_USE_AVX512)
    nnue_all_attacks_avx512(pos, at);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2()) { nnue_all_attacks_avx2(pos, at); return; }
#endif
    nnue_all_attacks_table(pos, at);
#endif
}
#endif

static inline void nnue_get_state(const S_BOARD *pos, NNUE_State *s) {
    const U64 *t = pos->byTypeBB;
    U64 at[6][2];
    nnue_all_attacks(pos, at);
#ifdef PROBE_CHECK
    for (int s = WHITE; s <= BLACK; s++) {
        U64 x[6];
        nnue_side_attacks(pos, s, t[ALL_PIECES], x);
        for (int i = 0; i < 6; i++) if (x[i] != at[i][s]) { fprintf(stderr, "ATTACK MISMATCH\n"); abort(); }
    }
#endif
    memcpy(s->pieces, pos->pieces, sizeof(s->pieces));
    s->p0  = t[PAWN]   | t[BISHOP] | t[QUEEN];
    s->p1  = t[KNIGHT] | t[BISHOP] | t[KING];
    s->p2  = t[ROOK]   | t[QUEEN]  | t[KING];
    s->col = pos->byColorBB[BLACK];
    const U64 w = pos->byColorBB[WHITE] & ~t[KING], b = pos->byColorBB[BLACK] & ~t[KING];
    for (int i = 0; i < 6; i++) {
        s->rel[i] = (w & at[i][BLACK]) | (b & at[i][WHITE]);
        if (6 + i < NNUE_THR_CODES) s->rel[6 + i] = (w & at[i][WHITE]) | (b & at[i][BLACK]);
    }
}

static inline const NNUE_ThrT *nnue_thr_row(int us, int piece, int code, int sq, int flip) {
    int q = ((us == WHITE) ? sq : (sq ^ 56)) ^ flip;
    return g_weights->thr_w + (size_t)(code * NNUE_INPUT_SIZE + s_piece_offset[us][piece] + q) * NNUE_THR_WIDTH;
}

#define NNUE_MAX_THR (30 * NNUE_THR_CODES + 8)
typedef struct {
    const int16_t *add[72], *sub[72];
    const NNUE_ThrT *tadd[NNUE_MAX_THR], *tsub[NNUE_MAX_THR];
} NNUE_Rows;

#if NNUE_THR_WIDTH % 256 || NNUE_THR_WIDTH > NNUE_HIDDEN_SIZE
#error "NNUE_THR_WIDTH must be a multiple of 256, at most NNUE_HIDDEN_SIZE"
#endif

/* dst = src + piece rows + threat rows, one pass over register-sized tiles */
#if defined(NNUE_USE_NEON)
static inline void nnue_apply_mixed(int16_t *dst, const int16_t *src,
                                    const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                    const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts) {
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 128) {
        int16x8_t r[16];
        NNUE_UNROLL for (int k = 0; k < 16; k++) r[k] = vld1q_s16(src + base + 8 * k);
        for (int a = 0; a < na; a++) { const int16_t *w = add[a] + base;
            NNUE_UNROLL for (int k = 0; k < 16; k++) r[k] = vaddq_s16(r[k], vld1q_s16(w + 8 * k)); }
        for (int a = 0; a < ns; a++) { const int16_t *w = sub[a] + base;
            NNUE_UNROLL for (int k = 0; k < 16; k++) r[k] = vsubq_s16(r[k], vld1q_s16(w + 8 * k)); }
        if (base < NNUE_THR_WIDTH) for (int a = 0; a < nta; a++) { const int8_t *w = tadd[a] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) { int8x16_t v = vld1q_s8(w + 16 * k);
                r[2*k] = vaddw_s8(r[2*k], vget_low_s8(v)); r[2*k+1] = vaddw_high_s8(r[2*k+1], v); } }
        if (base < NNUE_THR_WIDTH) for (int a = 0; a < nts; a++) { const int8_t *w = tsub[a] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) { int8x16_t v = vld1q_s8(w + 16 * k);
                r[2*k] = vsubw_s8(r[2*k], vget_low_s8(v)); r[2*k+1] = vsubw_high_s8(r[2*k+1], v); } }
        NNUE_UNROLL for (int k = 0; k < 16; k++) vst1q_s16(dst + base + 8 * k, r[k]);
    }
}
#else
static inline void nnue_apply_mixed_scalar(int16_t *dst, const int16_t *src,
                                    const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                    const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts) {
    if (dst != src) memcpy(dst, src, NNUE_HIDDEN_SIZE * sizeof(int16_t));
    for (int a = 0; a < na; a++)  for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) dst[i] = (int16_t)(dst[i] + add[a][i]);
    for (int a = 0; a < ns; a++)  for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) dst[i] = (int16_t)(dst[i] - sub[a][i]);
    for (int a = 0; a < nta; a++) for (int i = 0; i < NNUE_THR_WIDTH; i++) dst[i] = (int16_t)(dst[i] + tadd[a][i]);
    for (int a = 0; a < nts; a++) for (int i = 0; i < NNUE_THR_WIDTH; i++) dst[i] = (int16_t)(dst[i] - tsub[a][i]);
}

#if defined(NNUE_X86_THREATS)
/* The _fwd kernels also return their half (or, for both sides, all) of the fast forward
 * pass: sum of u * u * out_w with u = clamp(acc, 0, QA). */
typedef int16_t NNUE_OutT;
#define NNUE_OUT_ROW(b) g_weights->out_w[b]
#define NNUE_MIXED_FWD_ARGS                                                                            \
        int16_t *dst, const int16_t *src,                                                              \
        const int16_t *const *add, int na, const int16_t *const *sub, int ns,                          \
        const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts, const NNUE_OutT *w
#define NNUE_MIXED_FWD_CACHE_ARGS                                                                      \
        int16_t *dst, int16_t *cache,                                                                  \
        const int16_t *const *add, int na, const int16_t *const *sub, int ns,                          \
        const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts, const NNUE_OutT *w
#define NNUE_BOTH_FWD_ARGS                                                                             \
        int16_t *NNUE_RESTRICT da, const int16_t *NNUE_RESTRICT sa, const NNUE_Rows *NNUE_RESTRICT ra, const NNUE_OutT *NNUE_RESTRICT wa, \
        int16_t *NNUE_RESTRICT db, const int16_t *NNUE_RESTRICT sb, const NNUE_Rows *NNUE_RESTRICT rb, const NNUE_OutT *NNUE_RESTRICT wb, \
        int na, int ns, int nta, int nts

#if defined(NNUE_HAVE_AVX2_DISPATCH)
/* AVX2: 8 registers of 16 lanes per tile */
NNUE_AVX2_FN
static NNUE_ALWAYS_INLINE int32_t nnue_mixed_avx2_n(int16_t *dst, int16_t *cache, const int16_t *src,
                                           const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                           const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts,
                                           const int16_t *w) {
    const __m256i zero = _mm256_setzero_si256(), qa = _mm256_set1_epi16(NNUE_QA);
    __m256i s[4] = { zero, zero, zero, zero };
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 16 * 8) {
        __m256i r[8];
        NNUE_UNROLL for (int k = 0; k < 8; k++) r[k] = _mm256_loadu_si256((const __m256i *)(src + base + 16 * k));
        for (int a = 0; a < na; a++) { const int16_t *x = add[a] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) r[k] = _mm256_add_epi16(r[k], _mm256_loadu_si256((const __m256i *)(x + 16 * k))); }
        for (int a = 0; a < ns; a++) { const int16_t *x = sub[a] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) r[k] = _mm256_sub_epi16(r[k], _mm256_loadu_si256((const __m256i *)(x + 16 * k))); }
        if (base < NNUE_THR_WIDTH) {
            for (int a = 0; a < nta; a++) { const int8_t *x = tadd[a] + base;
                NNUE_UNROLL for (int k = 0; k < 8; k++) r[k] = _mm256_add_epi16(r[k], _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(x + 16 * k)))); }
            for (int a = 0; a < nts; a++) { const int8_t *x = tsub[a] + base;
                NNUE_UNROLL for (int k = 0; k < 8; k++) r[k] = _mm256_sub_epi16(r[k], _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(x + 16 * k)))); }
        }
        NNUE_UNROLL for (int k = 0; k < 8; k++) {
            _mm256_storeu_si256((__m256i *)(dst + base + 16 * k), r[k]);
            if (cache) _mm256_storeu_si256((__m256i *)(cache + base + 16 * k), r[k]);
            if (w) {
                const __m256i u = _mm256_min_epi16(_mm256_max_epi16(r[k], zero), qa);
                s[k & 3] = _mm256_add_epi32(s[k & 3], _mm256_madd_epi16(_mm256_mullo_epi16(u, _mm256_loadu_si256((const __m256i *)(w + base + 16 * k))), u));
            }
        }
    }
    return w ? nnue_hsum_epi32_avx2(_mm256_add_epi32(_mm256_add_epi32(s[0], s[1]), _mm256_add_epi32(s[2], s[3]))) : 0;
}
NNUE_AVX2_FN
static NNUE_NOINLINE void nnue_apply_mixed_avx2(int16_t *dst, const int16_t *src,
                                    const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                    const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts) {
    nnue_mixed_avx2_n(dst, NULL, src, add, na, sub, ns, tadd, nta, tsub, nts, NULL);
}
#if !NNUE_PAIRWISE
NNUE_AVX2_FN
static NNUE_NOINLINE int32_t nnue_apply_mixed_fwd_avx2(NNUE_MIXED_FWD_ARGS) {
    if (na == 1 && ns == 1) return nnue_mixed_avx2_n(dst, NULL, src, add, 1, sub, 1, tadd, nta, tsub, nts, w);
    if (na == 1 && ns == 2) return nnue_mixed_avx2_n(dst, NULL, src, add, 1, sub, 2, tadd, nta, tsub, nts, w);
    return nnue_mixed_avx2_n(dst, NULL, src, add, na, sub, ns, tadd, nta, tsub, nts, w);
}
NNUE_AVX2_FN
static NNUE_NOINLINE int32_t nnue_apply_mixed_fwd_cache_avx2(NNUE_MIXED_FWD_CACHE_ARGS) {
    return nnue_mixed_avx2_n(dst, cache, cache, add, na, sub, ns, tadd, nta, tsub, nts, w);
}
NNUE_AVX2_FN
static NNUE_ALWAYS_INLINE int32_t nnue_both_avx2_n(NNUE_BOTH_FWD_ARGS) {
    const __m256i zero = _mm256_setzero_si256(), qa = _mm256_set1_epi16(NNUE_QA);
    __m256i s[4] = { zero, zero, zero, zero };
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 16 * 4) {
        __m256i a[4], b[4];
        NNUE_UNROLL for (int k = 0; k < 4; k++) { a[k] = _mm256_loadu_si256((const __m256i *)(sa + base + 16 * k)); b[k] = _mm256_loadu_si256((const __m256i *)(sb + base + 16 * k)); }
        NNUE_UNROLL for (int i = 0; i < na; i++) { const int16_t *x = ra->add[i] + base, *y = rb->add[i] + base;
            NNUE_UNROLL for (int k = 0; k < 4; k++) { a[k] = _mm256_add_epi16(a[k], _mm256_loadu_si256((const __m256i *)(x + 16 * k))); b[k] = _mm256_add_epi16(b[k], _mm256_loadu_si256((const __m256i *)(y + 16 * k))); } }
        NNUE_UNROLL for (int i = 0; i < ns; i++) { const int16_t *x = ra->sub[i] + base, *y = rb->sub[i] + base;
            NNUE_UNROLL for (int k = 0; k < 4; k++) { a[k] = _mm256_sub_epi16(a[k], _mm256_loadu_si256((const __m256i *)(x + 16 * k))); b[k] = _mm256_sub_epi16(b[k], _mm256_loadu_si256((const __m256i *)(y + 16 * k))); } }
        if (base < NNUE_THR_WIDTH) {
            for (int i = 0; i < nta; i++) { const int8_t *x = ra->tadd[i] + base, *y = rb->tadd[i] + base;
                NNUE_UNROLL for (int k = 0; k < 4; k++) { a[k] = _mm256_add_epi16(a[k], _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(x + 16 * k)))); b[k] = _mm256_add_epi16(b[k], _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(y + 16 * k)))); } }
            for (int i = 0; i < nts; i++) { const int8_t *x = ra->tsub[i] + base, *y = rb->tsub[i] + base;
                NNUE_UNROLL for (int k = 0; k < 4; k++) { a[k] = _mm256_sub_epi16(a[k], _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(x + 16 * k)))); b[k] = _mm256_sub_epi16(b[k], _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i *)(y + 16 * k)))); } }
        }
        NNUE_UNROLL for (int k = 0; k < 4; k++) {
            _mm256_storeu_si256((__m256i *)(da + base + 16 * k), a[k]);
            _mm256_storeu_si256((__m256i *)(db + base + 16 * k), b[k]);
            const __m256i u = _mm256_min_epi16(_mm256_max_epi16(a[k], zero), qa), v = _mm256_min_epi16(_mm256_max_epi16(b[k], zero), qa);
            s[k & 1]       = _mm256_add_epi32(s[k & 1],       _mm256_madd_epi16(_mm256_mullo_epi16(u, _mm256_loadu_si256((const __m256i *)(wa + base + 16 * k))), u));
            s[2 + (k & 1)] = _mm256_add_epi32(s[2 + (k & 1)], _mm256_madd_epi16(_mm256_mullo_epi16(v, _mm256_loadu_si256((const __m256i *)(wb + base + 16 * k))), v));
        }
    }
    return nnue_hsum_epi32_avx2(_mm256_add_epi32(_mm256_add_epi32(s[0], s[1]), _mm256_add_epi32(s[2], s[3])));
}
NNUE_AVX2_FN
static NNUE_NOINLINE int32_t nnue_apply_both_fwd_avx2(NNUE_BOTH_FWD_ARGS) {
    if (na == 1 && ns == 1) return nnue_both_avx2_n(da, sa, ra, wa, db, sb, rb, wb, 1, 1, nta, nts);
    if (na == 1 && ns == 2) return nnue_both_avx2_n(da, sa, ra, wa, db, sb, rb, wb, 1, 2, nta, nts);
    return nnue_both_avx2_n(da, sa, ra, wa, db, sb, rb, wb, na, ns, nta, nts);
}
#endif /* !NNUE_PAIRWISE */
#endif /* NNUE_HAVE_AVX2_DISPATCH */

#if defined(NNUE_USE_AVX512)
/* AVX-512: 16 registers of 32 lanes per tile, or 8 if the threat rows end inside that */
#define NNUE_THR_TILE_512 (NNUE_THR_WIDTH % 512 ? 8 : 16)
NNUE_AVX512_FN
static NNUE_ALWAYS_INLINE int32_t nnue_mixed_avx512_n(int16_t *dst, int16_t *cache, const int16_t *src,
                                           const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                           const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts,
                                           const int16_t *w) {
    const __m512i zero = _mm512_setzero_si512(), qa = _mm512_set1_epi16(NNUE_QA);
    __m512i s[4] = { zero, zero, zero, zero };
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 32 * NNUE_THR_TILE_512) {
        __m512i r[NNUE_THR_TILE_512];
        NNUE_UNROLL for (int k = 0; k < NNUE_THR_TILE_512; k++) r[k] = _mm512_loadu_si512((const void *)(src + base + 32 * k));
        for (int a = 0; a < na; a++) { const int16_t *x = add[a] + base;
            NNUE_UNROLL for (int k = 0; k < NNUE_THR_TILE_512; k++) r[k] = _mm512_add_epi16(r[k], _mm512_loadu_si512((const void *)(x + 32 * k))); }
        for (int a = 0; a < ns; a++) { const int16_t *x = sub[a] + base;
            NNUE_UNROLL for (int k = 0; k < NNUE_THR_TILE_512; k++) r[k] = _mm512_sub_epi16(r[k], _mm512_loadu_si512((const void *)(x + 32 * k))); }
        if (base < NNUE_THR_WIDTH) {
            for (int a = 0; a < nta; a++) { const int8_t *x = tadd[a] + base;
                NNUE_UNROLL for (int k = 0; k < NNUE_THR_TILE_512; k++) r[k] = _mm512_add_epi16(r[k], _mm512_cvtepi8_epi16(_mm256_loadu_si256((const __m256i *)(x + 32 * k)))); }
            for (int a = 0; a < nts; a++) { const int8_t *x = tsub[a] + base;
                NNUE_UNROLL for (int k = 0; k < NNUE_THR_TILE_512; k++) r[k] = _mm512_sub_epi16(r[k], _mm512_cvtepi8_epi16(_mm256_loadu_si256((const __m256i *)(x + 32 * k)))); }
        }
        NNUE_UNROLL for (int k = 0; k < NNUE_THR_TILE_512; k++) {
            _mm512_storeu_si512((void *)(dst + base + 32 * k), r[k]);
            if (cache) _mm512_storeu_si512((void *)(cache + base + 32 * k), r[k]);
            if (w) {
                const __m512i u = _mm512_min_epi16(_mm512_max_epi16(r[k], zero), qa);
                s[k & 3] = _mm512_add_epi32(s[k & 3], _mm512_madd_epi16(_mm512_mullo_epi16(u, _mm512_loadu_si512((const void *)(w + base + 32 * k))), u));
            }
        }
    }
    return w ? _mm512_reduce_add_epi32(_mm512_add_epi32(_mm512_add_epi32(s[0], s[1]), _mm512_add_epi32(s[2], s[3]))) : 0;
}
NNUE_AVX512_FN
static NNUE_NOINLINE void nnue_apply_mixed_avx512(int16_t *dst, const int16_t *src,
                                    const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                    const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts) {
    nnue_mixed_avx512_n(dst, NULL, src, add, na, sub, ns, tadd, nta, tsub, nts, NULL);
}
#if !NNUE_PAIRWISE
NNUE_AVX512_FN
static NNUE_NOINLINE int32_t nnue_apply_mixed_fwd_avx512(NNUE_MIXED_FWD_ARGS) {
    if (na == 1 && ns == 1) return nnue_mixed_avx512_n(dst, NULL, src, add, 1, sub, 1, tadd, nta, tsub, nts, w);
    if (na == 1 && ns == 2) return nnue_mixed_avx512_n(dst, NULL, src, add, 1, sub, 2, tadd, nta, tsub, nts, w);
    return nnue_mixed_avx512_n(dst, NULL, src, add, na, sub, ns, tadd, nta, tsub, nts, w);
}
NNUE_AVX512_FN
static NNUE_NOINLINE int32_t nnue_apply_mixed_fwd_cache_avx512(NNUE_MIXED_FWD_CACHE_ARGS) {
    return nnue_mixed_avx512_n(dst, cache, cache, add, na, sub, ns, tadd, nta, tsub, nts, w);
}
NNUE_AVX512_FN
static NNUE_ALWAYS_INLINE int32_t nnue_both_avx512_n(NNUE_BOTH_FWD_ARGS) {
    const __m512i zero = _mm512_setzero_si512(), qa = _mm512_set1_epi16(NNUE_QA);
    __m512i s[4] = { zero, zero, zero, zero };
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 32 * 8) {
        __m512i a[8], b[8];
        NNUE_UNROLL for (int k = 0; k < 8; k++) { a[k] = _mm512_loadu_si512((const void *)(sa + base + 32 * k)); b[k] = _mm512_loadu_si512((const void *)(sb + base + 32 * k)); }
        NNUE_UNROLL for (int i = 0; i < na; i++) { const int16_t *x = ra->add[i] + base, *y = rb->add[i] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) { a[k] = _mm512_add_epi16(a[k], _mm512_loadu_si512((const void *)(x + 32 * k))); b[k] = _mm512_add_epi16(b[k], _mm512_loadu_si512((const void *)(y + 32 * k))); } }
        NNUE_UNROLL for (int i = 0; i < ns; i++) { const int16_t *x = ra->sub[i] + base, *y = rb->sub[i] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) { a[k] = _mm512_sub_epi16(a[k], _mm512_loadu_si512((const void *)(x + 32 * k))); b[k] = _mm512_sub_epi16(b[k], _mm512_loadu_si512((const void *)(y + 32 * k))); } }
        if (base < NNUE_THR_WIDTH) {
            for (int i = 0; i < nta; i++) { const int8_t *x = ra->tadd[i] + base, *y = rb->tadd[i] + base;
                NNUE_UNROLL for (int k = 0; k < 8; k++) { a[k] = _mm512_add_epi16(a[k], _mm512_cvtepi8_epi16(_mm256_loadu_si256((const __m256i *)(x + 32 * k)))); b[k] = _mm512_add_epi16(b[k], _mm512_cvtepi8_epi16(_mm256_loadu_si256((const __m256i *)(y + 32 * k)))); } }
            for (int i = 0; i < nts; i++) { const int8_t *x = ra->tsub[i] + base, *y = rb->tsub[i] + base;
                NNUE_UNROLL for (int k = 0; k < 8; k++) { a[k] = _mm512_sub_epi16(a[k], _mm512_cvtepi8_epi16(_mm256_loadu_si256((const __m256i *)(x + 32 * k)))); b[k] = _mm512_sub_epi16(b[k], _mm512_cvtepi8_epi16(_mm256_loadu_si256((const __m256i *)(y + 32 * k)))); } }
        }
        NNUE_UNROLL for (int k = 0; k < 8; k++) {
            _mm512_storeu_si512((void *)(da + base + 32 * k), a[k]);
            _mm512_storeu_si512((void *)(db + base + 32 * k), b[k]);
            const __m512i u = _mm512_min_epi16(_mm512_max_epi16(a[k], zero), qa), v = _mm512_min_epi16(_mm512_max_epi16(b[k], zero), qa);
            s[k & 1]       = _mm512_add_epi32(s[k & 1],       _mm512_madd_epi16(_mm512_mullo_epi16(u, _mm512_loadu_si512((const void *)(wa + base + 32 * k))), u));
            s[2 + (k & 1)] = _mm512_add_epi32(s[2 + (k & 1)], _mm512_madd_epi16(_mm512_mullo_epi16(v, _mm512_loadu_si512((const void *)(wb + base + 32 * k))), v));
        }
    }
    return _mm512_reduce_add_epi32(_mm512_add_epi32(_mm512_add_epi32(s[0], s[1]), _mm512_add_epi32(s[2], s[3])));
}
NNUE_AVX512_FN
static NNUE_NOINLINE int32_t nnue_apply_both_fwd_avx512(NNUE_BOTH_FWD_ARGS) {
    if (na == 1 && ns == 1) return nnue_both_avx512_n(da, sa, ra, wa, db, sb, rb, wb, 1, 1, nta, nts);
    if (na == 1 && ns == 2) return nnue_both_avx512_n(da, sa, ra, wa, db, sb, rb, wb, 1, 2, nta, nts);
    return nnue_both_avx512_n(da, sa, ra, wa, db, sb, rb, wb, na, ns, nta, nts);
}
#endif /* !NNUE_PAIRWISE */
#endif /* NNUE_USE_AVX512 */
#endif /* NNUE_X86_THREATS */

#if defined(UNIVERSAL_BUILD)
static void (*s_apply_mixed)(int16_t *dst, const int16_t *src,
                             const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                             const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts) = nnue_apply_mixed_scalar;
#endif
static inline void nnue_apply_mixed(int16_t *dst, const int16_t *src,
                                    const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                    const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts) {
#if defined(UNIVERSAL_BUILD)
    s_apply_mixed(dst, src, add, na, sub, ns, tadd, nta, tsub, nts);
#elif defined(NNUE_USE_AVX512)
    nnue_apply_mixed_avx512(dst, src, add, na, sub, ns, tadd, nta, tsub, nts);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2()) { nnue_apply_mixed_avx2(dst, src, add, na, sub, ns, tadd, nta, tsub, nts); return; }
#endif
    nnue_apply_mixed_scalar(dst, src, add, na, sub, ns, tadd, nta, tsub, nts);
#endif
}
#endif

#if defined(NNUE_USE_NEON) && !NNUE_PAIRWISE
#if defined(__ARM_FEATURE_MATMUL_INT8) && NNUE_QA == 255
#define NNUE_BYTE_DOT 1     /* sum u*u*w as 256 * sum hi(u*u)*w + sum lo(u*u)*w */
typedef int8_t NNUE_OutT;
#define NNUE_OUT_ROW(b) g_weights->out_w8[b]
#else
#define NNUE_BYTE_DOT 0
typedef int16_t NNUE_OutT;
#define NNUE_OUT_ROW(b) g_weights->out_w[b]
#endif
/* nnue_apply_mixed() plus this perspective's half of the fast forward pass */
static inline __attribute__((always_inline)) int32_t nnue_apply_mixed_fwd_n(int16_t *dst, int16_t *cache, const int16_t *src,
                                           const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                           const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts,
                                           const NNUE_OutT *NNUE_RESTRICT w) {
#if !NNUE_BYTE_DOT
    const int16x8_t zero = vdupq_n_s16(0), qa = vdupq_n_s16(NNUE_QA);
#endif
    int32x4_t s[8];
    for (int k = 0; k < 8; k++) s[k] = vdupq_n_s32(0);
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 128) {
        int16x8_t r[16];
        NNUE_UNROLL for (int k = 0; k < 16; k++) r[k] = vld1q_s16(src + base + 8 * k);
        for (int a = 0; a < na; a++) { const int16_t *x = add[a] + base;
            NNUE_UNROLL for (int k = 0; k < 16; k++) r[k] = vaddq_s16(r[k], vld1q_s16(x + 8 * k)); }
        for (int a = 0; a < ns; a++) { const int16_t *x = sub[a] + base;
            NNUE_UNROLL for (int k = 0; k < 16; k++) r[k] = vsubq_s16(r[k], vld1q_s16(x + 8 * k)); }
        if (base < NNUE_THR_WIDTH) for (int a = 0; a < nta; a++) { const int8_t *x = tadd[a] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) { int8x16_t v = vld1q_s8(x + 16 * k);
                r[2*k] = vaddw_s8(r[2*k], vget_low_s8(v)); r[2*k+1] = vaddw_high_s8(r[2*k+1], v); } }
        if (base < NNUE_THR_WIDTH) for (int a = 0; a < nts; a++) { const int8_t *x = tsub[a] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) { int8x16_t v = vld1q_s8(x + 16 * k);
                r[2*k] = vsubw_s8(r[2*k], vget_low_s8(v)); r[2*k+1] = vsubw_high_s8(r[2*k+1], v); } }
#if NNUE_BYTE_DOT
        NNUE_UNROLL for (int k = 0; k < 8; k++) {
            const int16x8_t r0 = r[2 * k], r1 = r[2 * k + 1];
            vst1q_s16_x2(dst + base + 16 * k, ((int16x8x2_t){{ r0, r1 }}));
            if (cache) vst1q_s16_x2(cache + base + 16 * k, ((int16x8x2_t){{ r0, r1 }}));
            const uint8x16_t u = vqmovun_high_s16(vqmovun_s16(r0), r1);     /* clamps to 0..255 = QA */
            const uint8x16_t q0 = vreinterpretq_u8_u16(vmull_u8(vget_low_u8(u), vget_low_u8(u)));
            const uint8x16_t q1 = vreinterpretq_u8_u16(vmull_high_u8(u, u));
            const int8x16_t ow = vld1q_s8(w + base + 16 * k);
            s[k & 3]       = vusdotq_s32(s[k & 3],       vuzp1q_u8(q0, q1), ow);
            s[4 + (k & 3)] = vusdotq_s32(s[4 + (k & 3)], vuzp2q_u8(q0, q1), ow);
        }
#else
        NNUE_UNROLL for (int k = 0; k < 16; k++) {
            vst1q_s16(dst + base + 8 * k, r[k]);
            if (cache) vst1q_s16(cache + base + 8 * k, r[k]);
            int16x8_t u = vminq_s16(vmaxq_s16(r[k], zero), qa);
            int16x8_t uw = vmulq_s16(u, vld1q_s16(w + base + 8 * k));
            s[(2 * k) & 7]     = vmlal_s16(s[(2 * k) & 7], vget_low_s16(uw), vget_low_s16(u));
            s[(2 * k + 1) & 7] = vmlal_high_s16(s[(2 * k + 1) & 7], uw, u);
        }
#endif
    }
#if NNUE_BYTE_DOT
    NNUE_UNROLL for (int k = 0; k < 4; k++) { s[k] = vaddq_s32(s[k], vshlq_n_s32(s[4 + k], 8)); s[4 + k] = vdupq_n_s32(0); }
#endif
    int32x4_t a = vaddq_s32(vaddq_s32(s[0], s[1]), vaddq_s32(s[2], s[3]));
    int32x4_t b = vaddq_s32(vaddq_s32(s[4], s[5]), vaddq_s32(s[6], s[7]));
    return vaddvq_s32(vaddq_s32(a, b));
}
static NNUE_NOINLINE int32_t nnue_apply_mixed_fwd(int16_t *NNUE_RESTRICT dst, const int16_t *NNUE_RESTRICT src,
                                                  const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                                  const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts,
                                                  const NNUE_OutT *NNUE_RESTRICT w) {
    /* constant counts let the compiler unroll quiet moves and captures */
    if (na == 1 && ns == 1) return nnue_apply_mixed_fwd_n(dst, NULL, src, add, 1, sub, 1, tadd, nta, tsub, nts, w);
    if (na == 1 && ns == 2) return nnue_apply_mixed_fwd_n(dst, NULL, src, add, 1, sub, 2, tadd, nta, tsub, nts, w);
    return nnue_apply_mixed_fwd_n(dst, NULL, src, add, na, sub, ns, tadd, nta, tsub, nts, w);
}
/* Finny refresh: updates the cache entry in place, copies it to dst and returns the partial sum */
static NNUE_NOINLINE int32_t nnue_apply_mixed_fwd_cache(int16_t *dst, int16_t *cache,
                                                        const int16_t *const *add, int na, const int16_t *const *sub, int ns,
                                                        const NNUE_ThrT *const *tadd, int nta, const NNUE_ThrT *const *tsub, int nts,
                                                        const NNUE_OutT *w) {
    return nnue_apply_mixed_fwd_n(dst, cache, cache, add, na, sub, ns, tadd, nta, tsub, nts, w);
}


/* Both perspectives of one move in one pass. They always have the same row counts,
 * so sharing the loops halves the hard-to-predict loop exits. */
static inline __attribute__((always_inline)) int32_t nnue_apply_both_fwd_n(
        int16_t *NNUE_RESTRICT da, const int16_t *NNUE_RESTRICT sa, const NNUE_Rows *NNUE_RESTRICT ra, const NNUE_OutT *NNUE_RESTRICT wa,
        int16_t *NNUE_RESTRICT db, const int16_t *NNUE_RESTRICT sb, const NNUE_Rows *NNUE_RESTRICT rb, const NNUE_OutT *NNUE_RESTRICT wb,
        int na, int ns, int nta, int nts) {
#if !NNUE_BYTE_DOT
    const int16x8_t zero = vdupq_n_s16(0), qa = vdupq_n_s16(NNUE_QA);
#endif
    int32x4_t s[8];
    for (int k = 0; k < 8; k++) s[k] = vdupq_n_s32(0);
    for (int base = 0; base < NNUE_HIDDEN_SIZE; base += 64) {
        int16x8_t a[8], b[8];
        NNUE_UNROLL for (int k = 0; k < 8; k++) { a[k] = vld1q_s16(sa + base + 8 * k); b[k] = vld1q_s16(sb + base + 8 * k); }
        NNUE_UNROLL for (int i = 0; i < na; i++) { const int16_t *x = ra->add[i] + base, *y = rb->add[i] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) { a[k] = vaddq_s16(a[k], vld1q_s16(x + 8 * k)); b[k] = vaddq_s16(b[k], vld1q_s16(y + 8 * k)); } }
        NNUE_UNROLL for (int i = 0; i < ns; i++) { const int16_t *x = ra->sub[i] + base, *y = rb->sub[i] + base;
            NNUE_UNROLL for (int k = 0; k < 8; k++) { a[k] = vsubq_s16(a[k], vld1q_s16(x + 8 * k)); b[k] = vsubq_s16(b[k], vld1q_s16(y + 8 * k)); } }
        if (base < NNUE_THR_WIDTH) {
            for (int i = 0; i < nta; i++) { const int8_t *x = ra->tadd[i] + base, *y = rb->tadd[i] + base;
                NNUE_UNROLL for (int k = 0; k < 4; k++) { const int8x16_t u = vld1q_s8(x + 16 * k), v = vld1q_s8(y + 16 * k);
                    a[2*k] = vaddw_s8(a[2*k], vget_low_s8(u)); a[2*k+1] = vaddw_high_s8(a[2*k+1], u);
                    b[2*k] = vaddw_s8(b[2*k], vget_low_s8(v)); b[2*k+1] = vaddw_high_s8(b[2*k+1], v); } }
            for (int i = 0; i < nts; i++) { const int8_t *x = ra->tsub[i] + base, *y = rb->tsub[i] + base;
                NNUE_UNROLL for (int k = 0; k < 4; k++) { const int8x16_t u = vld1q_s8(x + 16 * k), v = vld1q_s8(y + 16 * k);
                    a[2*k] = vsubw_s8(a[2*k], vget_low_s8(u)); a[2*k+1] = vsubw_high_s8(a[2*k+1], u);
                    b[2*k] = vsubw_s8(b[2*k], vget_low_s8(v)); b[2*k+1] = vsubw_high_s8(b[2*k+1], v); } }
        }
        NNUE_UNROLL for (int k = 0; k < 8; k++) { vst1q_s16(da + base + 8 * k, a[k]); vst1q_s16(db + base + 8 * k, b[k]); }
#if NNUE_BYTE_DOT
        NNUE_UNROLL for (int k = 0; k < 4; k++) {
            const uint8x16_t u = vqmovun_high_s16(vqmovun_s16(a[2*k]), a[2*k+1]), v = vqmovun_high_s16(vqmovun_s16(b[2*k]), b[2*k+1]);
            const uint8x16_t u0 = vreinterpretq_u8_u16(vmull_u8(vget_low_u8(u), vget_low_u8(u))), u1 = vreinterpretq_u8_u16(vmull_high_u8(u, u));
            const uint8x16_t v0 = vreinterpretq_u8_u16(vmull_u8(vget_low_u8(v), vget_low_u8(v))), v1 = vreinterpretq_u8_u16(vmull_high_u8(v, v));
            const int8x16_t p = vld1q_s8(wa + base + 16 * k), q = vld1q_s8(wb + base + 16 * k);
            s[k] = vusdotq_s32(vusdotq_s32(s[k], vuzp1q_u8(u0, u1), p), vuzp1q_u8(v0, v1), q);
            s[4 + k] = vusdotq_s32(vusdotq_s32(s[4 + k], vuzp2q_u8(u0, u1), p), vuzp2q_u8(v0, v1), q);
        }
#else
        NNUE_UNROLL for (int k = 0; k < 8; k++) {
            const int16x8_t u = vminq_s16(vmaxq_s16(a[k], zero), qa), v = vminq_s16(vmaxq_s16(b[k], zero), qa);
            const int16x8_t p = vmulq_s16(u, vld1q_s16(wa + base + 8 * k)), q = vmulq_s16(v, vld1q_s16(wb + base + 8 * k));
            s[k] = vmlal_high_s16(vmlal_s16(s[k], vget_low_s16(p), vget_low_s16(u)), p, u);
            s[k] = vmlal_high_s16(vmlal_s16(s[k], vget_low_s16(q), vget_low_s16(v)), q, v);
        }
#endif
    }
#if NNUE_BYTE_DOT
    NNUE_UNROLL for (int k = 0; k < 4; k++) { s[k] = vaddq_s32(s[k], vshlq_n_s32(s[4 + k], 8)); s[4 + k] = vdupq_n_s32(0); }
#endif
    return vaddvq_s32(vaddq_s32(vaddq_s32(vaddq_s32(s[0], s[1]), vaddq_s32(s[2], s[3])), vaddq_s32(vaddq_s32(s[4], s[5]), vaddq_s32(s[6], s[7]))));
}
static NNUE_NOINLINE int32_t nnue_apply_both_fwd(int16_t *da, const int16_t *sa, const NNUE_Rows *ra, const NNUE_OutT *wa,
                                                 int16_t *db, const int16_t *sb, const NNUE_Rows *rb, const NNUE_OutT *wb,
                                                 int na, int ns, int nta, int nts) {
    if (na == 1 && ns == 1) return nnue_apply_both_fwd_n(da, sa, ra, wa, db, sb, rb, wb, 1, 1, nta, nts);
    if (na == 1 && ns == 2) return nnue_apply_both_fwd_n(da, sa, ra, wa, db, sb, rb, wb, 1, 2, nta, nts);
    return nnue_apply_both_fwd_n(da, sa, ra, wa, db, sb, rb, wb, na, ns, nta, nts);
}
#define NNUE_FUSED 1
static inline int nnue_can_fuse(void) { return 1; }
#elif defined(NNUE_X86_THREATS) && !NNUE_PAIRWISE
#define NNUE_FUSED 1
#if defined(UNIVERSAL_BUILD)
/* NULL on CPUs without AVX2 */
static int32_t (*s_apply_both_fwd)(NNUE_BOTH_FWD_ARGS) = NULL;
static int32_t (*s_apply_mixed_fwd)(NNUE_MIXED_FWD_ARGS) = NULL;
static int32_t (*s_apply_mixed_fwd_cache)(NNUE_MIXED_FWD_CACHE_ARGS) = NULL;
static inline int nnue_can_fuse(void) { return s_apply_both_fwd != NULL; }
#define nnue_apply_both_fwd       s_apply_both_fwd
#define nnue_apply_mixed_fwd      s_apply_mixed_fwd
#define nnue_apply_mixed_fwd_cache s_apply_mixed_fwd_cache
#elif defined(NNUE_USE_AVX512)
static inline int nnue_can_fuse(void) { return 1; }
#define nnue_apply_both_fwd       nnue_apply_both_fwd_avx512
#define nnue_apply_mixed_fwd      nnue_apply_mixed_fwd_avx512
#define nnue_apply_mixed_fwd_cache nnue_apply_mixed_fwd_cache_avx512
#else
static inline int nnue_can_fuse(void) { return cpu_supports_avx2(); }
#define nnue_apply_both_fwd       nnue_apply_both_fwd_avx2
#define nnue_apply_mixed_fwd      nnue_apply_mixed_fwd_avx2
#define nnue_apply_mixed_fwd_cache nnue_apply_mixed_fwd_cache_avx2
#endif
#else
#define NNUE_FUSED 0
#endif

/* Feature changes between two positions, independent of the perspective.
 * Entries are square | piece << 6 | code * 768 << 10. */
typedef struct {
    int na, ns, nta, nts;
    uint32_t add[72], sub[72];
    uint32_t tadd[NNUE_MAX_THR], tsub[NNUE_MAX_THR];
} NNUE_Delta;

/* Append the squares of `b`. Most masks hold at most two, so those are written
 * without branching on how many there are. */
static inline int nnue_push(uint32_t *NNUE_RESTRICT out, int n, U64 b, const int8_t *pieces, uint32_t code) {
    do {
        NNUE_UNROLL for (int k = 0; k < 2; k++) {
            const int sq = __builtin_ctzll(b | (1ULL << 63));
            out[n] = (uint32_t)sq | (uint32_t)(uint8_t)pieces[sq] << 6 | code;
            n += b != 0;
            b &= b - 1;
        }
    } while (__builtin_expect(b != 0, 0));
    return n;
}

static inline void nnue_delta(const NNUE_State *o, const NNUE_State *n, NNUE_Delta *d) {
    int nta = 0, nts = 0;
    const U64 pd = (o->p0 ^ n->p0) | (o->p1 ^ n->p1) | (o->p2 ^ n->p2) | (o->col ^ n->col);
    d->na = nnue_push(d->add, 0, pd & (n->p0 | n->p1 | n->p2), n->pieces, 0);
    d->ns = nnue_push(d->sub, 0, pd & (o->p0 | o->p1 | o->p2), o->pieces, 0);
    for (uint32_t c = 0; c < NNUE_THR_CODES; c++) {
        const U64 td = pd | (o->rel[c] ^ n->rel[c]);
        nta = nnue_push(d->tadd, nta, td & n->rel[c], n->pieces, c * NNUE_INPUT_SIZE << 10);
        nts = nnue_push(d->tsub, nts, td & o->rel[c], o->pieces, c * NNUE_INPUT_SIZE << 10);
    }
    d->nta = nta; d->nts = nts;
}


/* Row pointers for one perspective. Written without calls or tables so that the
 * compiler handles several entries per step. */
static inline void nnue_rows(const uint32_t *NNUE_RESTRICT e, int n, uint32_t sqx, uint32_t us,
                             uintptr_t base, uint32_t row_bytes, uintptr_t *NNUE_RESTRICT out) {
#if defined(NNUE_USE_NEON)
    const uint32x4_t vx = vdupq_n_u32(sqx), vu = vdupq_n_u32(us), m9 = vdupq_n_u32(0x1FF), one = vdupq_n_u32(1);
    const uint64x2_t vb = vdupq_n_u64(base);
    const uint32x2_t vr = vdup_n_u32(row_bytes);
    int k = 0;
    do {    /* both arrays have room for the overrun */
        const uint32x4_t v = vld1q_u32(e + k);
        uint32x4_t i = veorq_u32(vandq_u32(v, m9), vx);
        i = vsraq_n_u32(i, v, 10);
        i = vmlaq_n_u32(i, veorq_u32(vandq_u32(vshrq_n_u32(v, 9), one), vu), 384);
        vst1q_u64((uint64_t *)out + k,     vmlal_u32(vb, vget_low_u32(i), vr));
        vst1q_u64((uint64_t *)out + k + 2, vmlal_u32(vb, vget_high_u32(i), vr));
        k += 4;
    } while (k < n);
#else
    for (int k = 0; k < n; k++) {
        const uint32_t i = ((e[k] & 0x1FF) ^ sqx) + (e[k] >> 10) + 384 * ((e[k] >> 9 & 1) ^ us);
        out[k] = base + (uintptr_t)i * row_bytes;
    }
#endif
}

#if defined(NNUE_X86_THREATS)
/* nnue_rows() eight at a time; both arrays have room for the overrun */
#if !defined(NNUE_HAVE_AVX2_DISPATCH)
#define NNUE_ROWS_FN NNUE_AVX512_FN
#else
#define NNUE_ROWS_FN NNUE_AVX2_FN
#endif
NNUE_ROWS_FN
static NNUE_ALWAYS_INLINE void nnue_rows_avx2(const uint32_t *NNUE_RESTRICT e, int n, uint32_t sqx, uint32_t us,
                                              uintptr_t base, uint32_t row_bytes, uintptr_t *NNUE_RESTRICT out) {
    const __m256i vx = _mm256_set1_epi32((int)sqx), vu = _mm256_set1_epi32((int)(us << 9));
    const __m256i m9 = _mm256_set1_epi32(0x1FF), side = _mm256_set1_epi32(0x200);
    const __m256i vb = _mm256_set1_epi64x((long long)base), vr = _mm256_set1_epi64x(row_bytes);
    int k = 0;
    do {
        const __m256i v = _mm256_loadu_si256((const __m256i *)(e + k));
        const __m256i c = _mm256_xor_si256(_mm256_and_si256(v, side), vu);      /* 512 or 0; minus a quarter: 384 or 0 */
        __m256i i = _mm256_add_epi32(_mm256_xor_si256(_mm256_and_si256(v, m9), vx), _mm256_srli_epi32(v, 10));
        i = _mm256_add_epi32(i, _mm256_sub_epi32(c, _mm256_srli_epi32(c, 2)));
        const __m256i lo = _mm256_cvtepu32_epi64(_mm256_castsi256_si128(i)), hi = _mm256_cvtepu32_epi64(_mm256_extracti128_si256(i, 1));
        _mm256_storeu_si256((__m256i *)(out + k),     _mm256_add_epi64(vb, _mm256_mul_epu32(lo, vr)));
        _mm256_storeu_si256((__m256i *)(out + k + 4), _mm256_add_epi64(vb, _mm256_mul_epu32(hi, vr)));
        k += 8;
    } while (k < n);
}
#endif

#define NNUE_DELTA_ROWS_BODY(ROWS) do {                                                                        \
    /* piece codes hold the type as 1..6, so both tables are addressed one type (64 rows) early */             \
    const uint32_t sqx = (uint32_t)((us == WHITE ? 0 : 56) ^ flip), pr = NNUE_HIDDEN_SIZE * sizeof(int16_t);   \
    const uintptr_t pb = (uintptr_t)(g_weights->ft_w + (size_t)bkt * NNUE_INPUT_SIZE * NNUE_HIDDEN_SIZE) - (uintptr_t)64 * pr; \
    const uintptr_t tb = (uintptr_t)g_weights->thr_w - (uintptr_t)64 * NNUE_THR_WIDTH;                         \
    const uint32_t u = us != WHITE;                                                                            \
    ROWS(d->add,  d->na,  sqx, u, pb, pr, (uintptr_t *)r->add);                                                \
    ROWS(d->sub,  d->ns,  sqx, u, pb, pr, (uintptr_t *)r->sub);                                                \
    ROWS(d->tadd, d->nta, sqx, u, tb, NNUE_THR_WIDTH, (uintptr_t *)r->tadd);                                   \
    ROWS(d->tsub, d->nts, sqx, u, tb, NNUE_THR_WIDTH, (uintptr_t *)r->tsub);                                   \
} while (0)

#if defined(NNUE_X86_THREATS)
NNUE_ROWS_FN
static NNUE_NOINLINE void nnue_delta_rows_avx2(int us, int flip, int bkt, const NNUE_Delta *d, NNUE_Rows *r) {
    NNUE_DELTA_ROWS_BODY(nnue_rows_avx2);
}
#endif

static inline void nnue_delta_rows(int us, int flip, int bkt, const NNUE_Delta *d, NNUE_Rows *r) {
#if defined(UNIVERSAL_BUILD) && defined(NNUE_X86_THREATS)
    if (s_all_attacks != nnue_all_attacks_table) { nnue_delta_rows_avx2(us, flip, bkt, d, r); return; }
#elif defined(NNUE_USE_AVX512)
    nnue_delta_rows_avx2(us, flip, bkt, d, r);
    return;
#elif defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2()) { nnue_delta_rows_avx2(us, flip, bkt, d, r); return; }
#endif
    NNUE_DELTA_ROWS_BODY(nnue_rows);
}

/* Move an accumulator from the position described by `o` to the one described by `n`. */
static void nnue_move_acc(int us, int flip, int bkt, const NNUE_State *o, const NNUE_State *n,
                          const int16_t *src, int16_t *dst) {
    NNUE_Delta d;
    NNUE_Rows r;
    nnue_delta(o, n, &d);
    nnue_delta_rows(us, flip, bkt, &d, &r);
    nnue_apply_mixed(dst, src, r.add, d.na, r.sub, d.ns, r.tadd, d.nta, r.tsub, d.nts);
}

static inline NNUE_CacheEntry *nnue_cache_entry(S_BOARD *pos, int us, int flip, int bkt) {
    NNUE_CacheEntry *e = &pos->search->nnue_cache[us][flip != 0][bkt];
    if (e->gen != g_nnue_cache_gen) {
        memcpy(e->acc, g_weights->ft_b, sizeof(e->acc));
        memset(&e->state, 0, sizeof(e->state));
        e->gen = g_nnue_cache_gen;
    }
    return e;
}

static void nnue_refresh_from_cache(S_BOARD *pos, int us, const NNUE_State *n, int16_t *dst, int flip, int bkt) {
    NNUE_CacheEntry *e = nnue_cache_entry(pos, us, flip, bkt);
    nnue_move_acc(us, flip, bkt, &e->state, n, e->acc, e->acc);
    e->state = *n;
    memcpy(dst, e->acc, sizeof(e->acc));
}

/* Bring both perspectives of the current ply up to date. Each one starts from
 * the nearest computed ancestor with the same king bucket and mirror, else from the
 * Finny cache; plies in between stay uncomputed. */
static inline const NNUE_Accumulator *nnue_threat_ancestor(const S_BOARD *pos, int ply, int c, int flip, int bkt) {
    const NNUE_Accumulator *accs = pos->search->nnue_accumulators;
    const uint8_t *accIdx = pos->search->accIdx;
    for (int p = ply - 1; p >= 0 && ply - p <= 8; p--) {
        const NNUE_Accumulator *x = &accs[accIdx[p]];
        if (accIdx[p] == accIdx[ply] || !x->computed[c]) continue;
        return (x->flip[c] == flip && x->bucket[c] == bkt) ? x : NULL;
    }
    return NULL;
}

static int nnue_update_threat_acc(S_BOARD *pos, int ply, int stm, int bucket) {
    NNUE_Accumulator *cur = &pos->search->nnue_accumulators[pos->search->accIdx[ply]];
    const NNUE_Accumulator *a[2] = { NULL, NULL };
    int todo[2];
    nnue_get_state(pos, &cur->state);
    for (int c = WHITE; c <= BLACK; c++) {
        todo[c] = !cur->computed[c];
        if (!todo[c]) continue;
        nnue_king_state(pos, c, &cur->flip[c], &cur->bucket[c]);
        a[c] = nnue_threat_ancestor(pos, ply, c, cur->flip[c], cur->bucket[c]);
    }
    cur->computed[WHITE] = cur->computed[BLACK] = 1;

    /* Common case: both perspectives continue from the same ancestor */
    if (a[WHITE] && a[WHITE] == a[BLACK]) {
        NNUE_Delta d;
        NNUE_Rows u, t;
        const int oth = stm ^ 1;
        const NNUE_Accumulator *x = a[WHITE];
        nnue_delta(&x->state, &cur->state, &d);
        nnue_delta_rows(stm, cur->flip[stm], cur->bucket[stm], &d, &u);
        nnue_delta_rows(oth, cur->flip[oth], cur->bucket[oth], &d, &t);
        if (!g_out_needs_exact) {
            if (!(d.nta | d.nts) && d.na == 1 && d.ns == 1)
                return nnue_acc_1add_1sub_forward(cur->accumulation[stm], x->accumulation[stm], u.add[0], u.sub[0],
                                                  cur->accumulation[oth], x->accumulation[oth], t.add[0], t.sub[0], bucket);
#if NNUE_FUSED
            if (nnue_can_fuse()) {
                const NNUE_OutT *w = NNUE_OUT_ROW(bucket);
                int32_t s = nnue_apply_both_fwd(cur->accumulation[stm], x->accumulation[stm], &u, w,
                                                cur->accumulation[oth], x->accumulation[oth], &t, w + NNUE_HIDDEN_SIZE, d.na, d.ns, d.nta, d.nts);
                return nnue_finish(s, bucket);
            }
#endif
        }
        nnue_apply_mixed(cur->accumulation[stm], x->accumulation[stm], u.add, d.na, u.sub, d.ns, u.tadd, d.nta, u.tsub, d.nts);
        nnue_apply_mixed(cur->accumulation[oth], x->accumulation[oth], t.add, d.na, t.sub, d.ns, t.tadd, d.nta, t.tsub, d.nts);
        return nnue_forward(cur->accumulation[stm], cur->accumulation[oth], bucket);
    }

#if NNUE_FUSED
    /* One side changed king bucket or mirror (or has another ancestor): still one pass per side */
    if (!g_out_needs_exact && nnue_can_fuse() && todo[WHITE] && todo[BLACK]) {
        int32_t s = 0;
        for (int c = WHITE; c <= BLACK; c++) {
            const NNUE_OutT *w = NNUE_OUT_ROW(bucket) + (c == stm ? 0 : NNUE_HIDDEN_SIZE);
            NNUE_CacheEntry *e = a[c] ? NULL : nnue_cache_entry(pos, c, cur->flip[c], cur->bucket[c]);
            NNUE_Delta d;
            NNUE_Rows r;
            nnue_delta(e ? &e->state : &a[c]->state, &cur->state, &d);
            nnue_delta_rows(c, cur->flip[c], cur->bucket[c], &d, &r);
            if (e) {
                s += nnue_apply_mixed_fwd_cache(cur->accumulation[c], e->acc, r.add, d.na, r.sub, d.ns, r.tadd, d.nta, r.tsub, d.nts, w);
                e->state = cur->state;
            } else s += nnue_apply_mixed_fwd(cur->accumulation[c], a[c]->accumulation[c], r.add, d.na, r.sub, d.ns, r.tadd, d.nta, r.tsub, d.nts, w);
        }
        return nnue_finish(s, bucket);
    }
#endif
    for (int c = WHITE; c <= BLACK; c++) {
        if (!todo[c]) continue;
        if (a[c]) nnue_move_acc(c, cur->flip[c], cur->bucket[c], &a[c]->state, &cur->state, a[c]->accumulation[c], cur->accumulation[c]);
        else      nnue_refresh_from_cache(pos, c, &cur->state, cur->accumulation[c], cur->flip[c], cur->bucket[c]);
    }
    return nnue_forward(cur->accumulation[stm], cur->accumulation[stm ^ 1], bucket);
}
#endif /* NNUE_THREATS */

/* ── Evaluation ──────────────────────────────────────────────────────────── */
static inline int nnue_output_bucket(const S_BOARD *pos) {
    int pieces = COUNTBIT(pos->byTypeBB[ALL_PIECES]);
    int bucket = (pieces - 2) >> 2;
    if (bucket < 0) bucket = 0;
    else if (bucket > 7) bucket = 7;
    return bucket;
}

static NNUE_NOINLINE int nnue_eval_fresh(const S_BOARD *pos, int stm, int other, int bucket) {
    ALIGN64 int16_t acc[2][NNUE_HIDDEN_SIZE];
    nnue_refresh_both_fresh(pos, acc[WHITE], acc[BLACK], NULL, NULL, NULL, NULL);
    return nnue_forward(acc[stm], acc[other], bucket);
}

#if NNUE_THREATS
int nnue_eval(S_BOARD *pos) {
    if (!nnue_loaded || !g_weights) return 0;
    const int stm = pos->side, bucket = nnue_output_bucket(pos), ply = pos->ply;
    if (!pos->search || ply < 0 || ply >= MAXDEPTH) {
        static const NNUE_State empty;
        ALIGN64 int16_t acc[2][NNUE_HIDDEN_SIZE];
        NNUE_State s;
        nnue_get_state(pos, &s);
        for (int c = WHITE; c <= BLACK; c++) {
            uint8_t flip, bkt;
            nnue_king_state(pos, c, &flip, &bkt);
            nnue_move_acc(c, flip, bkt, &empty, &s, g_weights->ft_b, acc[c]);
        }
        return nnue_forward(acc[stm], acc[stm ^ 1], bucket);
    }
    NNUE_Accumulator *cur = &pos->search->nnue_accumulators[pos->search->accIdx[ply]];
    if (!cur->computed[WHITE] || !cur->computed[BLACK]) return nnue_update_threat_acc(pos, ply, stm, bucket);
    return nnue_forward(cur->accumulation[stm], cur->accumulation[stm ^ 1], bucket);
}
#else
int nnue_eval(S_BOARD *pos) {
    if (!nnue_loaded || !g_weights) return 0;

    int stm = pos->side;
    int other = stm ^ 1;
    int bucket = nnue_output_bucket(pos);
    int ply = pos->ply;

    /* No search stack (e.g. a UCI "eval" command) or beyond it: evaluate
     * from scratch without touching the cache. */
    if (!pos->search || ply < 0 || ply >= MAXDEPTH) {
        return nnue_eval_fresh(pos, stm, other, bucket);
    }

    NNUE_Accumulator *accs = pos->search->nnue_accumulators;
    const uint8_t *accIdx = pos->search->accIdx;
    uint8_t curIdx = accIdx[ply];
    NNUE_Accumulator *curAcc = &accs[curIdx];

    /* Already computed (including null-move children aliasing their parent) */
    if (curAcc->computed[WHITE] && curAcc->computed[BLACK]) {
        return nnue_forward(curAcc->accumulation[stm], curAcc->accumulation[other], bucket);
    }

    /* Hot 1-ply fused update + forward pass: avoids re-reading 4 KB from L1 */
    if (!g_out_needs_exact && ply > 0) {
        uint8_t prevIdx = accIdx[ply - 1];
        NNUE_Accumulator *prevAcc = &accs[prevIdx];
        const DirtyPiece *dp = &pos->search->dirtyPieces[ply];
        if (prevIdx != curIdx &&
            prevAcc->computed[WHITE] && prevAcc->computed[BLACK] &&
            !dp->refresh[WHITE] && !dp->refresh[BLACK] &&
            dp->add_count == 1 && (dp->remove_count == 1 || dp->remove_count == 2)) {
            uint8_t fw = prevAcc->flip[WHITE];
            uint8_t fb = prevAcc->flip[BLACK];
            uint8_t bw = prevAcc->bucket[WHITE];
            uint8_t bb = prevAcc->bucket[BLACK];
            uint8_t f_us = (stm == WHITE) ? fw : fb;
            uint8_t b_us = (stm == WHITE) ? bw : bb;
            uint8_t f_th = (other == WHITE) ? fw : fb;
            uint8_t b_th = (other == WHITE) ? bw : bb;

            curAcc->flip[WHITE]   = fw;
            curAcc->flip[BLACK]   = fb;
            curAcc->bucket[WHITE] = bw;
            curAcc->bucket[BLACK] = bb;
            curAcc->computed[WHITE] = 1;
            curAcc->computed[BLACK] = 1;

            if (dp->remove_count == 1) {
                return nnue_acc_1add_1sub_forward(
                    curAcc->accumulation[stm], prevAcc->accumulation[stm],
                    nnue_ft_row(stm, dp->piece_add[0], dp->to[0], f_us, b_us),
                    nnue_ft_row(stm, dp->piece_remove[0], dp->from[0], f_us, b_us),
                    curAcc->accumulation[other], prevAcc->accumulation[other],
                    nnue_ft_row(other, dp->piece_add[0], dp->to[0], f_th, b_th),
                    nnue_ft_row(other, dp->piece_remove[0], dp->from[0], f_th, b_th),
                    bucket);
            } else {
                return nnue_acc_1add_2sub_forward(
                    curAcc->accumulation[stm], prevAcc->accumulation[stm],
                    nnue_ft_row(stm, dp->piece_add[0], dp->to[0], f_us, b_us),
                    nnue_ft_row(stm, dp->piece_remove[0], dp->from[0], f_us, b_us),
                    nnue_ft_row(stm, dp->piece_remove[1], dp->from[1], f_us, b_us),
                    curAcc->accumulation[other], prevAcc->accumulation[other],
                    nnue_ft_row(other, dp->piece_add[0], dp->to[0], f_th, b_th),
                    nnue_ft_row(other, dp->piece_remove[0], dp->from[0], f_th, b_th),
                    nnue_ft_row(other, dp->piece_remove[1], dp->from[1], f_th, b_th),
                    bucket);
            }
        }
    }

    nnue_update_accumulators_to_ply(pos, ply);

    return nnue_forward(curAcc->accumulation[stm], curAcc->accumulation[other], bucket);
}
#endif /* NNUE_THREATS */

/* ── Weight Loading & Initialization ─────────────────────────────────────── */
static void *nnue_aligned_alloc(size_t align, size_t size) {
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    /* Large pages: rows are read from all over the 6-9 MB of weights */
    const size_t huge = (size_t)2 << 20;
    if (size >= huge) {
        size = (size + huge - 1) & ~(huge - 1);
        void *p = goob_aligned_alloc(huge, size);
        if (p) madvise(p, size, MADV_HUGEPAGE);
        return p;
    }
#endif
    return goob_aligned_alloc(align, size);
}

static void nnue_aligned_free(void *p) {
    goob_aligned_free(p);
}

typedef struct {
    uint32_t version;
    uint32_t mirror;
    uint32_t pairwise;
    uint32_t king_buckets;
    uint32_t hidden_size;
    uint32_t output_buckets;
    uint32_t threats;
    uint32_t thr_width;
    int      tagged;
} NNUE_TrailerInfo;

static void nnue_parse_trailer(const unsigned char *buf, size_t len, NNUE_TrailerInfo *info) {
    info->tagged         = 0;
    info->version        = 1;
    info->mirror         = 0;
    info->pairwise       = 0;
    info->king_buckets   = 1;
    info->hidden_size    = 1024;
    info->output_buckets = 8;
    info->threats        = 0;
    info->thr_width      = 0;
    if (len >= NNUE_BULLET_PADDING && memcmp(buf, "GOOBNNUE", 8) == 0) {
        uint32_t fields[5];
        memcpy(fields, buf + 8, sizeof(fields));
        info->tagged         = 1;
        info->version        = fields[0];
        info->mirror         = fields[1] & 1u;
        info->pairwise       = (info->version >= 3) ? ((fields[1] >> 1) & 1u) : 0u;
        info->king_buckets   = fields[2];
        info->hidden_size    = fields[3];
        info->output_buckets = fields[4];
        info->threats        = (fields[1] & 8u) ? buf[28] : 0u;
        info->thr_width      = buf[29] ? buf[29] * 64u : info->hidden_size;
    }
}

static int nnue_validate_trailer(const unsigned char *buf, size_t len, const char *opened) {
    NNUE_TrailerInfo info;
    nnue_parse_trailer(buf, len, &info);
    if (info.threats != (uint32_t)NNUE_THREATS || (NNUE_THREATS && info.thr_width != (uint32_t)NNUE_THR_WIDTH)) {
        printf("info string NNUE error: '%s' has threat input set %u (%u neurons), this build expects %d (%d)\n", opened, info.threats, info.thr_width, NNUE_THREATS, NNUE_THR_WIDTH);
        fflush(stdout);
        return 0;
    }
    if (info.mirror != (uint32_t)NNUE_MIRROR ||
        info.pairwise != (uint32_t)NNUE_PAIRWISE ||
        info.king_buckets != (uint32_t)NNUE_KING_BUCKETS ||
        info.hidden_size != (uint32_t)NNUE_HIDDEN_SIZE ||
        info.output_buckets != (uint32_t)NNUE_OUTPUT_BUCKETS) {
        printf("info string NNUE error: architecture mismatch in '%s': "
               "expected (mirror=%d, pairwise=%d, king_buckets=%d, hidden=%d, out_buckets=%d), "
               "found %s (mirror=%u, pairwise=%u, king_buckets=%u, hidden=%u, out_buckets=%u)\n",
               opened,
               NNUE_MIRROR, NNUE_PAIRWISE, NNUE_KING_BUCKETS, NNUE_HIDDEN_SIZE, NNUE_OUTPUT_BUCKETS,
               info.tagged ? "GOOBNNUE tag" : "legacy/untagged",
               info.mirror, info.pairwise, info.king_buckets, info.hidden_size, info.output_buckets);
        fflush(stdout);
        return 0;
    }
    return 1;
}

int nnue_init(const char *path) {
    NNUE_Weights *w = NULL;
    const char *opened = NULL;

    if (path && path[0] && strcmp(path, "<empty>") != 0 && strcmp(path, "default") != 0) {
        FILE *f = fopen(path, "rb");
        if (f) {
            opened = path;
#if NNUE_THREATS
            /* A net without threat rows is shorter: check the trailer first so that the
             * message names the real problem instead of a missing block. */
            {
                unsigned char t[NNUE_BULLET_PADDING];
                memset(t, 0, sizeof(t));
                size_t got = (fseek(f, -(long)sizeof(t), SEEK_END) == 0) ? fread(t, 1, sizeof(t), f) : 0;
                rewind(f);
                if (!nnue_validate_trailer(t, got, opened)) {
                    fclose(f);
                    return 0;
                }
            }
#endif
            w = (NNUE_Weights *)nnue_aligned_alloc(64, sizeof(NNUE_Weights));
            if (!w) {
                fclose(f);
                return 0;
            }

            size_t read = 0;
            read += fread(w->ft_w, sizeof(int16_t), NNUE_FT_SIZE * NNUE_HIDDEN_SIZE, f);
            read += fread(w->ft_b, sizeof(int16_t), NNUE_HIDDEN_SIZE, f);
#if NNUE_THREATS
            if (fread(w->thr_w, 1, NNUE_THR_BYTES, f) != NNUE_THR_BYTES) read = 0;
#endif
            read += fread(w->out_w, sizeof(int16_t), NNUE_OUTPUT_BUCKETS * NNUE_OUT_DIM, f);
            read += fread(w->out_b, sizeof(int16_t), NNUE_OUTPUT_BUCKETS, f);

            unsigned char trailer[NNUE_BULLET_PADDING];
            memset(trailer, 0, sizeof(trailer));
            long extra = 0;
            size_t tlen = 0;
            {
                long here = ftell(f);
                tlen = fread(trailer, 1, NNUE_BULLET_PADDING, f);
                if (here >= 0 && fseek(f, 0, SEEK_END) == 0) {
                    long end = ftell(f);
                    if (end > here) extra = end - here;
                }
            }
            fclose(f);

            if (read < (size_t)NNUE_TOTAL_SHORTS) {
                printf("info string NNUE load failed: expected %zu shorts, read %zu\n",
                       (size_t)NNUE_TOTAL_SHORTS, read);
                fflush(stdout);
                nnue_aligned_free(w);
                return 0;
            }
            if (extra != 0 && extra != NNUE_BULLET_PADDING) {
                printf("info string NNUE warning: '%s' has %ld unexpected trailing bytes "
                       "(different architecture or layout?)\n", opened, extra);
            }
            if (!nnue_validate_trailer(trailer, tlen, opened)) {
                nnue_aligned_free(w);
                return 0;
            }
        } else {
            printf("info string NNUE: cannot open '%s'\n", path);
            fflush(stdout);
            return 0;
        }
    } else {
        /* No path specified, or "<empty>" / "default": use embedded weights */
        size_t payload_bytes = (size_t)NNUE_TOTAL_SHORTS * sizeof(int16_t) + NNUE_THR_BYTES;
        if (gEmbeddedNetSize < payload_bytes) {
            printf("info string NNUE error: embedded network is missing or too small (%u bytes)\n",
                   gEmbeddedNetSize);
            fflush(stdout);
            return 0;
        }
        opened = "embedded network (weights/quantised.bin)";
        size_t tlen = (gEmbeddedNetSize > payload_bytes) ? (gEmbeddedNetSize - payload_bytes) : 0;
        if (!nnue_validate_trailer(gEmbeddedNetData + payload_bytes, tlen, opened)) {
            return 0;
        }
        w = (NNUE_Weights *)nnue_aligned_alloc(64, sizeof(NNUE_Weights));
        if (!w) {
            printf("info string NNUE error: memory allocation failed\n");
            fflush(stdout);
            return 0;
        }
        memcpy(w, gEmbeddedNetData, payload_bytes);
    }

    int max_abs_out = 0;
    for (int b = 0; b < NNUE_OUTPUT_BUCKETS; b++) {
        for (int i = 0; i < NNUE_OUT_DIM; i++) {
            int v = w->out_w[b][i];
            if (v < 0) v = -v;
            if (v > max_abs_out) max_abs_out = v;
        }
    }

    nnue_init_piece_offset();

    NNUE_Weights *old = g_weights;
    g_weights = w;
    g_out_needs_exact = max_abs_out > NNUE_FAST_OUT_W_LIMIT;
#if NNUE_THREATS
    if (max_abs_out > 127) g_out_needs_exact = 1;
    for (int b = 0; b < NNUE_OUTPUT_BUCKETS; b++)
        for (int i = 0; i < NNUE_OUT_DIM; i++) w->out_w8[b][i] = (int8_t)w->out_w[b][i];
#endif
    nnue_loaded = 1;
    nnue_clear_caches();
#if defined(UNIVERSAL_BUILD)
    if (g_cpu_tier == ARCH_AVX512) {
        s_acc_apply         = nnue_acc_apply_avx512;
        s_acc_apply_finny   = nnue_acc_apply_finny_avx512;
        s_acc_1add_1sub     = nnue_acc_1add_1sub_avx512;
        s_acc_1add_2sub     = nnue_acc_1add_2sub_avx512;
        s_acc_1add_1sub_fwd = nnue_acc_1add_1sub_forward_avx512;
        s_acc_1add_2sub_fwd = nnue_acc_1add_2sub_forward_avx512;
        s_forward           = g_out_needs_exact ? nnue_forward_exact_avx512 : nnue_forward_avx512;
#if NNUE_THREATS && defined(NNUE_X86_THREATS)
        s_all_attacks       = nnue_all_attacks_avx512;
        s_apply_mixed       = nnue_apply_mixed_avx512;
#if NNUE_FUSED
        s_apply_both_fwd        = nnue_apply_both_fwd_avx512;
        s_apply_mixed_fwd       = nnue_apply_mixed_fwd_avx512;
        s_apply_mixed_fwd_cache = nnue_apply_mixed_fwd_cache_avx512;
#endif
#endif
    } else if (g_cpu_tier == ARCH_AVX2 || g_cpu_tier == ARCH_AVX2_BMI2) {
        s_acc_apply         = nnue_acc_apply_avx2;
        s_acc_apply_finny   = nnue_acc_apply_finny_avx2;
        s_acc_1add_1sub     = nnue_acc_1add_1sub_avx2;
        s_acc_1add_2sub     = nnue_acc_1add_2sub_avx2;
        s_acc_1add_1sub_fwd = nnue_acc_1add_1sub_forward_avx2;
        s_acc_1add_2sub_fwd = nnue_acc_1add_2sub_forward_avx2;
        s_forward           = g_out_needs_exact ? nnue_forward_exact_avx2 : nnue_forward_avx2;
#if NNUE_THREATS && defined(NNUE_X86_THREATS)
        s_all_attacks       = nnue_all_attacks_avx2;
        s_apply_mixed       = nnue_apply_mixed_avx2;
#if NNUE_FUSED
        s_apply_both_fwd        = nnue_apply_both_fwd_avx2;
        s_apply_mixed_fwd       = nnue_apply_mixed_fwd_avx2;
        s_apply_mixed_fwd_cache = nnue_apply_mixed_fwd_cache_avx2;
#endif
#endif
    } else {
        s_acc_apply         = nnue_acc_apply_scalar;
        s_acc_apply_finny   = nnue_acc_apply_finny_scalar;
        s_acc_1add_1sub     = nnue_acc_1add_1sub_scalar;
        s_acc_1add_2sub     = nnue_acc_1add_2sub_scalar;
        s_acc_1add_1sub_fwd = nnue_acc_1add_1sub_forward_scalar;
        s_acc_1add_2sub_fwd = nnue_acc_1add_2sub_forward_scalar;
        s_forward           = nnue_forward_scalar;
#if NNUE_THREATS && defined(NNUE_X86_THREATS)
        s_all_attacks       = nnue_all_attacks_table;
        s_apply_mixed       = nnue_apply_mixed_scalar;
#if NNUE_FUSED
        s_apply_both_fwd        = NULL;
        s_apply_mixed_fwd       = NULL;
        s_apply_mixed_fwd_cache = NULL;
#endif
#endif
    }
#endif
    if (old) nnue_aligned_free(old);

    printf("info string NNUE: loaded %s (mirror=%d, pairwise=%d, king_buckets=%d, hidden=%d)\n",
           opened, NNUE_MIRROR, NNUE_PAIRWISE, NNUE_KING_BUCKETS, NNUE_HIDDEN_SIZE);
    if (g_out_needs_exact) {
        printf("info string NNUE: output weights reach %d (fast kernel needs <= %d); "
               "using the exact kernel. Retrain with weight clipping for full speed.\n",
               max_abs_out, NNUE_FAST_OUT_W_LIMIT);
    }
    fflush(stdout);
    return 1;
}

#endif /* NNUE_IMPLEMENTATION */