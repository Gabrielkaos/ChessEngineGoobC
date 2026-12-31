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
 *   - Memory footprint (NNUE_KING_BUCKETS=4): ~6.03 MB (3,163,144 int16 values =
 *     6,326,288 bytes + 48-byte GOOBNNUE v2 architecture trailer = 6,326,336 bytes;
 *     1,607,744 bytes when NNUE_KING_BUCKETS=1).
 *   - Architecture trailer validation: nnue_init() verifies the 48-byte trailer
 *     (mirror flag, king_buckets, hidden_size, output_buckets) against compiled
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
#ifndef NNUE_DEEP
#define NNUE_DEEP              0
#endif
#if NNUE_PAIRWISE
#define NNUE_HALF_HIDDEN       (NNUE_HIDDEN_SIZE / 2)
#define NNUE_OUT_DIM           NNUE_HIDDEN_SIZE
#else
#define NNUE_OUT_DIM           (NNUE_HIDDEN_SIZE * 2)
#endif
#if NNUE_DEEP
#define NNUE_L2_SIZE           16
#define NNUE_L3_SIZE           32
#define NNUE_L1_CHUNKS         (NNUE_OUT_DIM / 4)
#define NNUE_QA1_DEEP          127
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

/* Trailing bytes bullet / GOOBNNUE v2/v3/v4 appends to pad the file to a multiple of 64. */
#define NNUE_BULLET_PADDING    48

#if NNUE_DEEP
#define NNUE_DEEP_PAYLOAD_BYTES \
    ((size_t)(NNUE_FT_SIZE * NNUE_HIDDEN_SIZE) * sizeof(int16_t) + \
     (size_t)(NNUE_HIDDEN_SIZE) * sizeof(int16_t) + \
     (size_t)(NNUE_OUTPUT_BUCKETS * NNUE_L1_CHUNKS * NNUE_L2_SIZE * 4) * sizeof(int8_t) + \
     (size_t)(NNUE_OUTPUT_BUCKETS * NNUE_L2_SIZE) * sizeof(int32_t) + \
     (size_t)(NNUE_OUTPUT_BUCKETS * NNUE_L3_SIZE * NNUE_L2_SIZE) * sizeof(int16_t) + \
     (size_t)(NNUE_OUTPUT_BUCKETS * NNUE_L3_SIZE) * sizeof(int32_t) + \
     (size_t)(NNUE_OUTPUT_BUCKETS * NNUE_L3_SIZE) * sizeof(int16_t) + \
     (size_t)(NNUE_OUTPUT_BUCKETS) * sizeof(int32_t))

typedef struct {
    ALIGN64 int16_t ft_w[NNUE_FT_SIZE * NNUE_HIDDEN_SIZE];
    ALIGN64 int16_t ft_b[NNUE_HIDDEN_SIZE];
    ALIGN64 int8_t  l1_w[NNUE_OUTPUT_BUCKETS][NNUE_L1_CHUNKS][NNUE_L2_SIZE][4];
    ALIGN64 int32_t l1_b[NNUE_OUTPUT_BUCKETS][NNUE_L2_SIZE];
    ALIGN64 int16_t l2_w[NNUE_OUTPUT_BUCKETS][NNUE_L3_SIZE][NNUE_L2_SIZE];
    ALIGN64 int32_t l2_b[NNUE_OUTPUT_BUCKETS][NNUE_L3_SIZE];
    ALIGN64 int16_t l3_w[NNUE_OUTPUT_BUCKETS][NNUE_L3_SIZE];
    ALIGN64 int32_t l3_b[NNUE_OUTPUT_BUCKETS];
} NNUE_Weights;

ALIGN64 static uint16_t s_nnue_nnz_lookup[256][8];
static void nnue_init_nnz_lookup(void) {
    for (int i = 0; i < 256; i++) {
        int c = 0;
        for (int b = 0; b < 8; b++) {
            s_nnue_nnz_lookup[i][b] = 0;
            if (i & (1 << b)) s_nnue_nnz_lookup[i][c++] = (uint16_t)b;
        }
    }
}
#else
#define NNUE_TOTAL_SHORTS      (NNUE_FT_SIZE * NNUE_HIDDEN_SIZE + \
                                NNUE_HIDDEN_SIZE + \
                                NNUE_OUTPUT_BUCKETS * NNUE_OUT_DIM + \
                                NNUE_OUTPUT_BUCKETS)

typedef struct {
    ALIGN64 int16_t ft_w[NNUE_FT_SIZE * NNUE_HIDDEN_SIZE];
    ALIGN64 int16_t ft_b[NNUE_HIDDEN_SIZE];
    ALIGN64 int16_t out_w[NNUE_OUTPUT_BUCKETS][NNUE_OUT_DIM];
    ALIGN64 int16_t out_b[NNUE_OUTPUT_BUCKETS];
} NNUE_Weights;
#endif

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

#if !NNUE_DEEP
/* Shared integer tail of the forward pass (identical for every kernel). */
static inline int32_t nnue_finish(int32_t sum, int bucket) {
    int32_t eval = sum / NNUE_QA;
    eval += g_weights->out_b[bucket];
    eval *= NNUE_SCALE;
    eval /= (NNUE_QA * NNUE_QB);
    return eval;
}
#endif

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

#if !NNUE_DEEP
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
#endif /* !NNUE_DEEP */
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

#if !NNUE_DEEP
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
#endif /* !NNUE_DEEP */
#endif /* NNUE_HAVE_AVX2_DISPATCH */

/* ── NEON forward pass (ARM64) ────────────────────────────────────────────
 * Same trick as the AVX2/AVX-512 fast kernels: (w * v) is formed in int16
 * (fits because |w| <= NNUE_FAST_OUT_W_LIMIT and v in [0, QA]), then a
 * widening multiply-accumulate by v gives w * v^2 in int32. Results are
 * bit-identical to nnue_forward_scalar. */
#if defined(NNUE_USE_NEON)
#if !NNUE_DEEP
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
#endif /* !NNUE_DEEP */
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

#if !NNUE_DEEP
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
#endif /* !NNUE_DEEP */

#if NNUE_DEEP
/* ── Deep Head Forward Pass (GOOBNNUE v4: 16 -> 32 -> 1 + L2[15] skip) ──── */
static inline int32_t nnue_deep_head_tail_scalar(const int32_t *z2_q, int bucket) {
    int16_t a2[NNUE_L2_SIZE];
    for (int j = 0; j < NNUE_L2_SIZE - 1; j++) {
        int32_t c = z2_q[j];
        if (c < 0) c = 0;
        else if (c > NNUE_QA1_DEEP) c = NNUE_QA1_DEEP;
        a2[j] = (int16_t)((c * c) / NNUE_QA1_DEEP);
    }
    a2[NNUE_L2_SIZE - 1] = 0;

    int16_t a3[NNUE_L3_SIZE];
    for (int k = 0; k < NNUE_L3_SIZE; k++) {
        int32_t acc = g_weights->l2_b[bucket][k];
        const int16_t *w2 = g_weights->l2_w[bucket][k];
        for (int j = 0; j < NNUE_L2_SIZE; j++) acc += (int32_t)a2[j] * (int32_t)w2[j];
        int32_t z3 = acc >> 6;
        if (z3 < 0) z3 = 0;
        else if (z3 > NNUE_QA1_DEEP) z3 = NNUE_QA1_DEEP;
        a3[k] = (int16_t)z3;
    }

    int32_t out = g_weights->l3_b[bucket] + z2_q[NNUE_L2_SIZE - 1] * NNUE_QB;
    const int16_t *w3 = g_weights->l3_w[bucket];
    for (int k = 0; k < NNUE_L3_SIZE; k++) out += (int32_t)a3[k] * (int32_t)w3[k];
    return (out * NNUE_SCALE) / (NNUE_QA1_DEEP * NNUE_QB);
}

static inline int32_t nnue_forward_deep_scalar(const int16_t *NNUE_RESTRICT us,
                                               const int16_t *NNUE_RESTRICT them, int bucket) {
    ALIGN64 int8_t x1[NNUE_OUT_DIM];
    const int16_t *views[2] = { us, them };
#if NNUE_PAIRWISE
    for (int v = 0; v < 2; v++) {
        const int16_t *in = views[v];
        int8_t *out = x1 + v * NNUE_HALF_HIDDEN;
        for (int i = 0; i < NNUE_HALF_HIDDEN; i++) {
            int32_t cl = in[i];
            int32_t ch = in[i + NNUE_HALF_HIDDEN];
            if (cl < 0) cl = 0;
            else if (cl > NNUE_QA) cl = NNUE_QA;
            if (ch < 0) ch = 0;
            else if (ch > NNUE_QA) ch = NNUE_QA;
            out[i] = (int8_t)((cl * ch + 256) >> 9);
        }
    }
#else
    for (int v = 0; v < 2; v++) {
        const int16_t *in = views[v];
        int8_t *out = x1 + v * NNUE_HIDDEN_SIZE;
        for (int i = 0; i < NNUE_HIDDEN_SIZE; i++) {
            int32_t c = in[i];
            if (c < 0) c = 0;
            else if (c > NNUE_QA) c = NNUE_QA;
            out[i] = (int8_t)((c * c + 256) >> 9);
        }
    }
#endif

    ALIGN64 int32_t acc2[NNUE_L2_SIZE];
    memcpy(acc2, g_weights->l1_b[bucket], sizeof(acc2));
    const int32_t *in32 = (const int32_t *)x1;
    for (int c = 0; c < NNUE_L1_CHUNKS; c++) {
        if (in32[c] == 0) continue;
        const int8_t *xc = x1 + c * 4;
        for (int j = 0; j < NNUE_L2_SIZE; j++) {
            const int8_t *wc = g_weights->l1_w[bucket][c][j];
            acc2[j] += (int32_t)xc[0] * (int32_t)wc[0]
                     + (int32_t)xc[1] * (int32_t)wc[1]
                     + (int32_t)xc[2] * (int32_t)wc[2]
                     + (int32_t)xc[3] * (int32_t)wc[3];
        }
    }
    int32_t z2_q[NNUE_L2_SIZE];
    for (int j = 0; j < NNUE_L2_SIZE; j++) z2_q[j] = acc2[j] >> 7;
    return nnue_deep_head_tail_scalar(z2_q, bucket);
}

#if defined(NNUE_USE_NEON)
/* Pack 32 int16 accumulator lanes into int8 SCReLU8 [0, 127] and return the
 * 8-bit chunk-4 non-zero bitmask (bit b set iff chunk b is non-zero). */
static inline uint8_t nnue_deep_pack32_neon(
    int16x8_t a0, int16x8_t a1, int16x8_t a2, int16x8_t a3,
    int8_t *NNUE_RESTRICT dst_x1, uint16x8_t vmask8) {
    uint8x8_t c0 = vqmovun_s16(a0);
    uint8x8_t c1 = vqmovun_s16(a1);
    uint8x8_t c2 = vqmovun_s16(a2);
    uint8x8_t c3 = vqmovun_s16(a3);
    uint16x8_t q0 = vmull_u8(c0, c0);
    uint16x8_t q1 = vmull_u8(c1, c1);
    uint16x8_t q2 = vmull_u8(c2, c2);
    uint16x8_t q3 = vmull_u8(c3, c3);
    uint8x16_t p0 = vrshrq_n_u8(vuzp2q_u8(vreinterpretq_u8_u16(q0), vreinterpretq_u8_u16(q1)), 1);
    uint8x16_t p1 = vrshrq_n_u8(vuzp2q_u8(vreinterpretq_u8_u16(q2), vreinterpretq_u8_u16(q3)), 1);
    vst1q_s8(dst_x1 + 0,  vreinterpretq_s8_u8(p0));
    vst1q_s8(dst_x1 + 16, vreinterpretq_s8_u8(p1));
    uint32x4_t t0 = vtstq_u32(vreinterpretq_u32_u8(p0), vreinterpretq_u32_u8(p0));
    uint32x4_t t1 = vtstq_u32(vreinterpretq_u32_u8(p1), vreinterpretq_u32_u8(p1));
    uint16x8_t pk = vtrn1q_u16(vreinterpretq_u16_u32(t0), vreinterpretq_u16_u32(t1));
    return (uint8_t)vaddvq_u16(vandq_u16(pk, vmask8));
}

#if NNUE_PAIRWISE
static inline uint8_t nnue_deep_pack32_pw_neon(
    int16x8_t lo0, int16x8_t lo1, int16x8_t lo2, int16x8_t lo3,
    int16x8_t hi0, int16x8_t hi1, int16x8_t hi2, int16x8_t hi3,
    int8_t *NNUE_RESTRICT dst_x1, uint16x8_t vmask8) {
    uint8x8_t al0 = vqmovun_s16(lo0), ah0 = vqmovun_s16(hi0);
    uint8x8_t al1 = vqmovun_s16(lo1), ah1 = vqmovun_s16(hi1);
    uint8x8_t al2 = vqmovun_s16(lo2), ah2 = vqmovun_s16(hi2);
    uint8x8_t al3 = vqmovun_s16(lo3), ah3 = vqmovun_s16(hi3);
    uint16x8_t q0 = vmull_u8(al0, ah0);
    uint16x8_t q1 = vmull_u8(al1, ah1);
    uint16x8_t q2 = vmull_u8(al2, ah2);
    uint16x8_t q3 = vmull_u8(al3, ah3);
    uint8x16_t p0 = vrshrq_n_u8(vuzp2q_u8(vreinterpretq_u8_u16(q0), vreinterpretq_u8_u16(q1)), 1);
    uint8x16_t p1 = vrshrq_n_u8(vuzp2q_u8(vreinterpretq_u8_u16(q2), vreinterpretq_u8_u16(q3)), 1);
    vst1q_s8(dst_x1 + 0,  vreinterpretq_s8_u8(p0));
    vst1q_s8(dst_x1 + 16, vreinterpretq_s8_u8(p1));
    uint32x4_t t0 = vtstq_u32(vreinterpretq_u32_u8(p0), vreinterpretq_u32_u8(p0));
    uint32x4_t t1 = vtstq_u32(vreinterpretq_u32_u8(p1), vreinterpretq_u32_u8(p1));
    uint16x8_t pk = vtrn1q_u16(vreinterpretq_u16_u32(t0), vreinterpretq_u16_u32(t1));
    return (uint8_t)vaddvq_u16(vandq_u16(pk, vmask8));
}
#endif

static inline int32_t nnue_deep_l1_to_out_neon(
    const int8_t *NNUE_RESTRICT x1,
    const uint8_t *NNUE_RESTRICT bitset,
    int bucket) {
    const uint32_t *in32 = (const uint32_t *)x1;
    const int8_t *w_bkt = &g_weights->l1_w[bucket][0][0][0];

#if defined(__ARM_FEATURE_DOTPROD)
    int32x4_t a0 = vld1q_s32(g_weights->l1_b[bucket] + 0);
    int32x4_t a1 = vld1q_s32(g_weights->l1_b[bucket] + 4);
    int32x4_t a2 = vld1q_s32(g_weights->l1_b[bucket] + 8);
    int32x4_t a3 = vld1q_s32(g_weights->l1_b[bucket] + 12);
    int32x4_t b0 = vdupq_n_s32(0), b1 = b0, b2 = b0, b3 = b0;
    int32x4_t c0 = vdupq_n_s32(0), c1 = c0, c2 = c0, c3 = c0;

    for (int g = 0; g < NNUE_L1_CHUNKS / 64; g++) {
        uint64_t bits;
        memcpy(&bits, bitset + g * 8, sizeof(bits));
        const uint32_t *in_base = in32 + g * 64;
        const int8_t *w_base = w_bkt + (size_t)(g * 64) * (NNUE_L2_SIZE * 4);
        while (bits) {
            int i0 = __builtin_ctzll(bits);
            bits &= bits - 1;
            if (!bits) {
                int8x16_t f0 = vreinterpretq_s8_u32(vdupq_n_u32(in_base[i0]));
                const int8_t *wp0 = w_base + (size_t)i0 * 64;
                a0 = vdotq_s32(a0, f0, vld1q_s8(wp0 + 0));
                a1 = vdotq_s32(a1, f0, vld1q_s8(wp0 + 16));
                a2 = vdotq_s32(a2, f0, vld1q_s8(wp0 + 32));
                a3 = vdotq_s32(a3, f0, vld1q_s8(wp0 + 48));
                break;
            }
            int i1 = __builtin_ctzll(bits);
            bits &= bits - 1;
            if (!bits) {
                int8x16_t f0 = vreinterpretq_s8_u32(vdupq_n_u32(in_base[i0]));
                int8x16_t f1 = vreinterpretq_s8_u32(vdupq_n_u32(in_base[i1]));
                const int8_t *wp0 = w_base + (size_t)i0 * 64;
                const int8_t *wp1 = w_base + (size_t)i1 * 64;
                a0 = vdotq_s32(a0, f0, vld1q_s8(wp0 + 0));
                b0 = vdotq_s32(b0, f1, vld1q_s8(wp1 + 0));
                a1 = vdotq_s32(a1, f0, vld1q_s8(wp0 + 16));
                b1 = vdotq_s32(b1, f1, vld1q_s8(wp1 + 16));
                a2 = vdotq_s32(a2, f0, vld1q_s8(wp0 + 32));
                b2 = vdotq_s32(b2, f1, vld1q_s8(wp1 + 32));
                a3 = vdotq_s32(a3, f0, vld1q_s8(wp0 + 48));
                b3 = vdotq_s32(b3, f1, vld1q_s8(wp1 + 48));
                break;
            }
            int i2 = __builtin_ctzll(bits);
            bits &= bits - 1;
            int8x16_t f0 = vreinterpretq_s8_u32(vdupq_n_u32(in_base[i0]));
            int8x16_t f1 = vreinterpretq_s8_u32(vdupq_n_u32(in_base[i1]));
            int8x16_t f2 = vreinterpretq_s8_u32(vdupq_n_u32(in_base[i2]));
            const int8_t *wp0 = w_base + (size_t)i0 * 64;
            const int8_t *wp1 = w_base + (size_t)i1 * 64;
            const int8_t *wp2 = w_base + (size_t)i2 * 64;
            a0 = vdotq_s32(a0, f0, vld1q_s8(wp0 + 0));
            b0 = vdotq_s32(b0, f1, vld1q_s8(wp1 + 0));
            c0 = vdotq_s32(c0, f2, vld1q_s8(wp2 + 0));
            a1 = vdotq_s32(a1, f0, vld1q_s8(wp0 + 16));
            b1 = vdotq_s32(b1, f1, vld1q_s8(wp1 + 16));
            c1 = vdotq_s32(c1, f2, vld1q_s8(wp2 + 16));
            a2 = vdotq_s32(a2, f0, vld1q_s8(wp0 + 32));
            b2 = vdotq_s32(b2, f1, vld1q_s8(wp1 + 32));
            c2 = vdotq_s32(c2, f2, vld1q_s8(wp2 + 32));
            a3 = vdotq_s32(a3, f0, vld1q_s8(wp0 + 48));
            b3 = vdotq_s32(b3, f1, vld1q_s8(wp1 + 48));
            c3 = vdotq_s32(c3, f2, vld1q_s8(wp2 + 48));
        }
    }
    int32x4_t r0 = vaddq_s32(vaddq_s32(a0, b0), c0);
    int32x4_t r1 = vaddq_s32(vaddq_s32(a1, b1), c1);
    int32x4_t r2 = vaddq_s32(vaddq_s32(a2, b2), c2);
    int32x4_t r3 = vaddq_s32(vaddq_s32(a3, b3), c3);
#else
    int32x4_t r0 = vld1q_s32(g_weights->l1_b[bucket] + 0);
    int32x4_t r1 = vld1q_s32(g_weights->l1_b[bucket] + 4);
    int32x4_t r2 = vld1q_s32(g_weights->l1_b[bucket] + 8);
    int32x4_t r3 = vld1q_s32(g_weights->l1_b[bucket] + 12);
    for (int g = 0; g < NNUE_L1_CHUNKS / 64; g++) {
        uint64_t bits;
        memcpy(&bits, bitset + g * 8, sizeof(bits));
        const uint32_t *in_base = in32 + g * 64;
        const int8_t *w_base = w_bkt + (size_t)(g * 64) * (NNUE_L2_SIZE * 4);
        while (bits) {
            int i0 = __builtin_ctzll(bits);
            bits &= bits - 1;
            int8x16_t f = vreinterpretq_s8_u32(vdupq_n_u32(in_base[i0]));
            const int8_t *wp = w_base + (size_t)i0 * 64;
            int8x16_t w0 = vld1q_s8(wp + 0), w1 = vld1q_s8(wp + 16), w2 = vld1q_s8(wp + 32), w3 = vld1q_s8(wp + 48);
            r0 = vpadalq_s16(r0, vpaddq_s16(vmull_s8(vget_low_s8(f), vget_low_s8(w0)), vmull_high_s8(f, w0)));
            r1 = vpadalq_s16(r1, vpaddq_s16(vmull_s8(vget_low_s8(f), vget_low_s8(w1)), vmull_high_s8(f, w1)));
            r2 = vpadalq_s16(r2, vpaddq_s16(vmull_s8(vget_low_s8(f), vget_low_s8(w2)), vmull_high_s8(f, w2)));
            r3 = vpadalq_s16(r3, vpaddq_s16(vmull_s8(vget_low_s8(f), vget_low_s8(w3)), vmull_high_s8(f, w3)));
        }
    }
#endif

    int32x4_t z0 = vshrq_n_s32(r0, 7);
    int32x4_t z1 = vshrq_n_s32(r1, 7);
    int32x4_t z2 = vshrq_n_s32(r2, 7);
    int32x4_t z3 = vshrq_n_s32(r3, 7);
    /* Extract unclamped linear skip lane L2[15] before clamping. */
    int32_t skip_q = vgetq_lane_s32(z3, 3);

    const int32x4_t zero32 = vdupq_n_s32(0);
    const int32x4_t max32  = vdupq_n_s32(NNUE_QA1_DEEP);
    uint16x8_t cl0 = vcombine_u16(vqmovun_s32(vminq_s32(z0, max32)), vqmovun_s32(vminq_s32(z1, max32)));
    uint16x8_t cl1 = vcombine_u16(vqmovun_s32(vminq_s32(z2, max32)), vqmovun_s32(vminq_s32(z3, max32)));

    /* Exact division-free (c * c) / 127 for all c in [0, 127]. */
    const uint16x8_t one16 = vdupq_n_u16(1);
    uint16x8_t sq0 = vmulq_u16(cl0, cl0);
    uint16x8_t sq1 = vmulq_u16(cl1, cl1);
    uint16x8_t t0  = vaddq_u16(sq0, one16);
    uint16x8_t t1  = vaddq_u16(sq1, one16);
    int16x8_t a2_0 = vreinterpretq_s16_u16(vshrq_n_u16(vaddq_u16(t0, vshrq_n_u16(t0, 7)), 7));
    int16x8_t a2_1 = vreinterpretq_s16_u16(vshrq_n_u16(vaddq_u16(t1, vshrq_n_u16(t1, 7)), 7));
    a2_1 = vsetq_lane_s16(0, a2_1, 7); /* pin a2[15] = 0 */

    /* Fused L2Affine (16 -> 32) + L3 CReLU + L3Transform (32 -> 1). */
    int32x4_t out_acc = vdupq_n_s32(0);
    for (int k = 0; k < NNUE_L3_SIZE; k += 4) {
        int32x4_t p0 = vmull_s16(vget_low_s16(a2_0), vget_low_s16(vld1q_s16(g_weights->l2_w[bucket][k + 0] + 0)));
        p0 = vmlal_high_s16(p0, a2_0, vld1q_s16(g_weights->l2_w[bucket][k + 0] + 0));
        p0 = vmlal_s16(p0, vget_low_s16(a2_1), vget_low_s16(vld1q_s16(g_weights->l2_w[bucket][k + 0] + 8)));
        p0 = vmlal_high_s16(p0, a2_1, vld1q_s16(g_weights->l2_w[bucket][k + 0] + 8));

        int32x4_t p1 = vmull_s16(vget_low_s16(a2_0), vget_low_s16(vld1q_s16(g_weights->l2_w[bucket][k + 1] + 0)));
        p1 = vmlal_high_s16(p1, a2_0, vld1q_s16(g_weights->l2_w[bucket][k + 1] + 0));
        p1 = vmlal_s16(p1, vget_low_s16(a2_1), vget_low_s16(vld1q_s16(g_weights->l2_w[bucket][k + 1] + 8)));
        p1 = vmlal_high_s16(p1, a2_1, vld1q_s16(g_weights->l2_w[bucket][k + 1] + 8));

        int32x4_t p2 = vmull_s16(vget_low_s16(a2_0), vget_low_s16(vld1q_s16(g_weights->l2_w[bucket][k + 2] + 0)));
        p2 = vmlal_high_s16(p2, a2_0, vld1q_s16(g_weights->l2_w[bucket][k + 2] + 0));
        p2 = vmlal_s16(p2, vget_low_s16(a2_1), vget_low_s16(vld1q_s16(g_weights->l2_w[bucket][k + 2] + 8)));
        p2 = vmlal_high_s16(p2, a2_1, vld1q_s16(g_weights->l2_w[bucket][k + 2] + 8));

        int32x4_t p3 = vmull_s16(vget_low_s16(a2_0), vget_low_s16(vld1q_s16(g_weights->l2_w[bucket][k + 3] + 0)));
        p3 = vmlal_high_s16(p3, a2_0, vld1q_s16(g_weights->l2_w[bucket][k + 3] + 0));
        p3 = vmlal_s16(p3, vget_low_s16(a2_1), vget_low_s16(vld1q_s16(g_weights->l2_w[bucket][k + 3] + 8)));
        p3 = vmlal_high_s16(p3, a2_1, vld1q_s16(g_weights->l2_w[bucket][k + 3] + 8));

        int32x4_t sum4 = vpaddq_s32(vpaddq_s32(p0, p1), vpaddq_s32(p2, p3));
        int32x4_t z3v  = vshrq_n_s32(vaddq_s32(sum4, vld1q_s32(g_weights->l2_b[bucket] + k)), 6);
        int32x4_t a3v  = vminq_s32(vmaxq_s32(z3v, zero32), max32);
        out_acc = vmlaq_s32(out_acc, a3v, vmovl_s16(vld1_s16(g_weights->l3_w[bucket] + k)));
    }
    int32_t out = g_weights->l3_b[bucket] + skip_q * NNUE_QB + vaddvq_s32(out_acc);
    return (out * NNUE_SCALE) / (NNUE_QA1_DEEP * NNUE_QB);
}

static inline int32_t nnue_forward_deep_neon(const int16_t *NNUE_RESTRICT us,
                                             const int16_t *NNUE_RESTRICT them, int bucket) {
    ALIGN64 int8_t x1[NNUE_OUT_DIM];
    ALIGN64 uint8_t bitset[NNUE_L1_CHUNKS / 8];
    ALIGN64 static const uint16_t mask8[8] = { 1, 16, 2, 32, 4, 64, 8, 128 };
    const uint16x8_t vmask8 = vld1q_u16(mask8);

    const int16_t *views[2] = { us, them };
    int bi = 0;
#if NNUE_PAIRWISE
    for (int v = 0; v < 2; v++) {
        const int16_t *in = views[v];
        int8_t *out = x1 + v * NNUE_HALF_HIDDEN;
        for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
            bitset[bi++] = nnue_deep_pack32_pw_neon(
                vld1q_s16(in + i + 0),
                vld1q_s16(in + i + 8),
                vld1q_s16(in + i + 16),
                vld1q_s16(in + i + 24),
                vld1q_s16(in + NNUE_HALF_HIDDEN + i + 0),
                vld1q_s16(in + NNUE_HALF_HIDDEN + i + 8),
                vld1q_s16(in + NNUE_HALF_HIDDEN + i + 16),
                vld1q_s16(in + NNUE_HALF_HIDDEN + i + 24),
                out + i, vmask8);
        }
    }
#else
    for (int v = 0; v < 2; v++) {
        const int16_t *in = views[v];
        int8_t *out = x1 + v * NNUE_HIDDEN_SIZE;
        for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
            bitset[bi++] = nnue_deep_pack32_neon(
                vld1q_s16(in + i + 0),
                vld1q_s16(in + i + 8),
                vld1q_s16(in + i + 16),
                vld1q_s16(in + i + 24),
                out + i, vmask8);
        }
    }
#endif
    return nnue_deep_l1_to_out_neon(x1, bitset, bucket);
}

static inline int32_t nnue_acc_1add_1sub_forward_deep_neon(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub_them,
    int bucket) {
    ALIGN64 int8_t x1[NNUE_OUT_DIM];
    ALIGN64 uint8_t bitset[NNUE_L1_CHUNKS / 8];
    ALIGN64 static const uint16_t mask8[8] = { 1, 16, 2, 32, 4, 64, 8, 128 };
    const uint16x8_t vmask8 = vld1q_u16(mask8);
    int bi = 0;

#if NNUE_PAIRWISE
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        int j = i + NNUE_HALF_HIDDEN;
        int16x8_t l0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 0),  vld1q_s16(add_us + i + 0)),  vld1q_s16(sub_us + i + 0));
        int16x8_t l1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 8),  vld1q_s16(add_us + i + 8)),  vld1q_s16(sub_us + i + 8));
        int16x8_t l2 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 16), vld1q_s16(add_us + i + 16)), vld1q_s16(sub_us + i + 16));
        int16x8_t l3 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 24), vld1q_s16(add_us + i + 24)), vld1q_s16(sub_us + i + 24));
        int16x8_t h0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + j + 0),  vld1q_s16(add_us + j + 0)),  vld1q_s16(sub_us + j + 0));
        int16x8_t h1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + j + 8),  vld1q_s16(add_us + j + 8)),  vld1q_s16(sub_us + j + 8));
        int16x8_t h2 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + j + 16), vld1q_s16(add_us + j + 16)), vld1q_s16(sub_us + j + 16));
        int16x8_t h3 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + j + 24), vld1q_s16(add_us + j + 24)), vld1q_s16(sub_us + j + 24));
        vst1q_s16(curr_us + i + 0,  l0); vst1q_s16(curr_us + i + 8,  l1);
        vst1q_s16(curr_us + i + 16, l2); vst1q_s16(curr_us + i + 24, l3);
        vst1q_s16(curr_us + j + 0,  h0); vst1q_s16(curr_us + j + 8,  h1);
        vst1q_s16(curr_us + j + 16, h2); vst1q_s16(curr_us + j + 24, h3);
        bitset[bi++] = nnue_deep_pack32_pw_neon(l0, l1, l2, l3, h0, h1, h2, h3, x1 + i, vmask8);
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        int j = i + NNUE_HALF_HIDDEN;
        int16x8_t l0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 0),  vld1q_s16(add_them + i + 0)),  vld1q_s16(sub_them + i + 0));
        int16x8_t l1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 8),  vld1q_s16(add_them + i + 8)),  vld1q_s16(sub_them + i + 8));
        int16x8_t l2 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 16), vld1q_s16(add_them + i + 16)), vld1q_s16(sub_them + i + 16));
        int16x8_t l3 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 24), vld1q_s16(add_them + i + 24)), vld1q_s16(sub_them + i + 24));
        int16x8_t h0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + j + 0),  vld1q_s16(add_them + j + 0)),  vld1q_s16(sub_them + j + 0));
        int16x8_t h1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + j + 8),  vld1q_s16(add_them + j + 8)),  vld1q_s16(sub_them + j + 8));
        int16x8_t h2 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + j + 16), vld1q_s16(add_them + j + 16)), vld1q_s16(sub_them + j + 16));
        int16x8_t h3 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + j + 24), vld1q_s16(add_them + j + 24)), vld1q_s16(sub_them + j + 24));
        vst1q_s16(curr_them + i + 0,  l0); vst1q_s16(curr_them + i + 8,  l1);
        vst1q_s16(curr_them + i + 16, l2); vst1q_s16(curr_them + i + 24, l3);
        vst1q_s16(curr_them + j + 0,  h0); vst1q_s16(curr_them + j + 8,  h1);
        vst1q_s16(curr_them + j + 16, h2); vst1q_s16(curr_them + j + 24, h3);
        bitset[bi++] = nnue_deep_pack32_pw_neon(l0, l1, l2, l3, h0, h1, h2, h3, x1 + NNUE_HALF_HIDDEN + i, vmask8);
    }
#else
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        int16x8_t v0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 0),  vld1q_s16(add_us + i + 0)),  vld1q_s16(sub_us + i + 0));
        int16x8_t v1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 8),  vld1q_s16(add_us + i + 8)),  vld1q_s16(sub_us + i + 8));
        int16x8_t v2 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 16), vld1q_s16(add_us + i + 16)), vld1q_s16(sub_us + i + 16));
        int16x8_t v3 = vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 24), vld1q_s16(add_us + i + 24)), vld1q_s16(sub_us + i + 24));
        vst1q_s16(curr_us + i + 0,  v0);
        vst1q_s16(curr_us + i + 8,  v1);
        vst1q_s16(curr_us + i + 16, v2);
        vst1q_s16(curr_us + i + 24, v3);
        bitset[bi++] = nnue_deep_pack32_neon(v0, v1, v2, v3, x1 + i, vmask8);
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        int16x8_t v0 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 0),  vld1q_s16(add_them + i + 0)),  vld1q_s16(sub_them + i + 0));
        int16x8_t v1 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 8),  vld1q_s16(add_them + i + 8)),  vld1q_s16(sub_them + i + 8));
        int16x8_t v2 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 16), vld1q_s16(add_them + i + 16)), vld1q_s16(sub_them + i + 16));
        int16x8_t v3 = vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 24), vld1q_s16(add_them + i + 24)), vld1q_s16(sub_them + i + 24));
        vst1q_s16(curr_them + i + 0,  v0);
        vst1q_s16(curr_them + i + 8,  v1);
        vst1q_s16(curr_them + i + 16, v2);
        vst1q_s16(curr_them + i + 24, v3);
        bitset[bi++] = nnue_deep_pack32_neon(v0, v1, v2, v3, x1 + NNUE_HIDDEN_SIZE + i, vmask8);
    }
#endif
    return nnue_deep_l1_to_out_neon(x1, bitset, bucket);
}

static inline int32_t nnue_acc_1add_2sub_forward_deep_neon(
    int16_t *NNUE_RESTRICT curr_us, const int16_t *NNUE_RESTRICT prev_us,
    const int16_t *NNUE_RESTRICT add_us, const int16_t *NNUE_RESTRICT sub0_us, const int16_t *NNUE_RESTRICT sub1_us,
    int16_t *NNUE_RESTRICT curr_them, const int16_t *NNUE_RESTRICT prev_them,
    const int16_t *NNUE_RESTRICT add_them, const int16_t *NNUE_RESTRICT sub0_them, const int16_t *NNUE_RESTRICT sub1_them,
    int bucket) {
    ALIGN64 int8_t x1[NNUE_OUT_DIM];
    ALIGN64 uint8_t bitset[NNUE_L1_CHUNKS / 8];
    ALIGN64 static const uint16_t mask8[8] = { 1, 16, 2, 32, 4, 64, 8, 128 };
    const uint16x8_t vmask8 = vld1q_u16(mask8);
    int bi = 0;

#if NNUE_PAIRWISE
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        int j = i + NNUE_HALF_HIDDEN;
        int16x8_t l0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 0),  vld1q_s16(add_us + i + 0)),  vld1q_s16(sub0_us + i + 0)),  vld1q_s16(sub1_us + i + 0));
        int16x8_t l1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 8),  vld1q_s16(add_us + i + 8)),  vld1q_s16(sub0_us + i + 8)),  vld1q_s16(sub1_us + i + 8));
        int16x8_t l2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 16), vld1q_s16(add_us + i + 16)), vld1q_s16(sub0_us + i + 16)), vld1q_s16(sub1_us + i + 16));
        int16x8_t l3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 24), vld1q_s16(add_us + i + 24)), vld1q_s16(sub0_us + i + 24)), vld1q_s16(sub1_us + i + 24));
        int16x8_t h0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + j + 0),  vld1q_s16(add_us + j + 0)),  vld1q_s16(sub0_us + j + 0)),  vld1q_s16(sub1_us + j + 0));
        int16x8_t h1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + j + 8),  vld1q_s16(add_us + j + 8)),  vld1q_s16(sub0_us + j + 8)),  vld1q_s16(sub1_us + j + 8));
        int16x8_t h2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + j + 16), vld1q_s16(add_us + j + 16)), vld1q_s16(sub0_us + j + 16)), vld1q_s16(sub1_us + j + 16));
        int16x8_t h3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + j + 24), vld1q_s16(add_us + j + 24)), vld1q_s16(sub0_us + j + 24)), vld1q_s16(sub1_us + j + 24));
        vst1q_s16(curr_us + i + 0,  l0); vst1q_s16(curr_us + i + 8,  l1);
        vst1q_s16(curr_us + i + 16, l2); vst1q_s16(curr_us + i + 24, l3);
        vst1q_s16(curr_us + j + 0,  h0); vst1q_s16(curr_us + j + 8,  h1);
        vst1q_s16(curr_us + j + 16, h2); vst1q_s16(curr_us + j + 24, h3);
        bitset[bi++] = nnue_deep_pack32_pw_neon(l0, l1, l2, l3, h0, h1, h2, h3, x1 + i, vmask8);
    }
    for (int i = 0; i < NNUE_HALF_HIDDEN; i += 32) {
        int j = i + NNUE_HALF_HIDDEN;
        int16x8_t l0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 0),  vld1q_s16(add_them + i + 0)),  vld1q_s16(sub0_them + i + 0)),  vld1q_s16(sub1_them + i + 0));
        int16x8_t l1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 8),  vld1q_s16(add_them + i + 8)),  vld1q_s16(sub0_them + i + 8)),  vld1q_s16(sub1_them + i + 8));
        int16x8_t l2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 16), vld1q_s16(add_them + i + 16)), vld1q_s16(sub0_them + i + 16)), vld1q_s16(sub1_them + i + 16));
        int16x8_t l3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 24), vld1q_s16(add_them + i + 24)), vld1q_s16(sub0_them + i + 24)), vld1q_s16(sub1_them + i + 24));
        int16x8_t h0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + j + 0),  vld1q_s16(add_them + j + 0)),  vld1q_s16(sub0_them + j + 0)),  vld1q_s16(sub1_them + j + 0));
        int16x8_t h1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + j + 8),  vld1q_s16(add_them + j + 8)),  vld1q_s16(sub0_them + j + 8)),  vld1q_s16(sub1_them + j + 8));
        int16x8_t h2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + j + 16), vld1q_s16(add_them + j + 16)), vld1q_s16(sub0_them + j + 16)), vld1q_s16(sub1_them + j + 16));
        int16x8_t h3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + j + 24), vld1q_s16(add_them + j + 24)), vld1q_s16(sub0_them + j + 24)), vld1q_s16(sub1_them + j + 24));
        vst1q_s16(curr_them + i + 0,  l0); vst1q_s16(curr_them + i + 8,  l1);
        vst1q_s16(curr_them + i + 16, l2); vst1q_s16(curr_them + i + 24, l3);
        vst1q_s16(curr_them + j + 0,  h0); vst1q_s16(curr_them + j + 8,  h1);
        vst1q_s16(curr_them + j + 16, h2); vst1q_s16(curr_them + j + 24, h3);
        bitset[bi++] = nnue_deep_pack32_pw_neon(l0, l1, l2, l3, h0, h1, h2, h3, x1 + NNUE_HALF_HIDDEN + i, vmask8);
    }
#else
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        int16x8_t v0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 0),  vld1q_s16(add_us + i + 0)),  vld1q_s16(sub0_us + i + 0)),  vld1q_s16(sub1_us + i + 0));
        int16x8_t v1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 8),  vld1q_s16(add_us + i + 8)),  vld1q_s16(sub0_us + i + 8)),  vld1q_s16(sub1_us + i + 8));
        int16x8_t v2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 16), vld1q_s16(add_us + i + 16)), vld1q_s16(sub0_us + i + 16)), vld1q_s16(sub1_us + i + 16));
        int16x8_t v3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_us + i + 24), vld1q_s16(add_us + i + 24)), vld1q_s16(sub0_us + i + 24)), vld1q_s16(sub1_us + i + 24));
        vst1q_s16(curr_us + i + 0,  v0);
        vst1q_s16(curr_us + i + 8,  v1);
        vst1q_s16(curr_us + i + 16, v2);
        vst1q_s16(curr_us + i + 24, v3);
        bitset[bi++] = nnue_deep_pack32_neon(v0, v1, v2, v3, x1 + i, vmask8);
    }
    for (int i = 0; i < NNUE_HIDDEN_SIZE; i += 32) {
        int16x8_t v0 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 0),  vld1q_s16(add_them + i + 0)),  vld1q_s16(sub0_them + i + 0)),  vld1q_s16(sub1_them + i + 0));
        int16x8_t v1 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 8),  vld1q_s16(add_them + i + 8)),  vld1q_s16(sub0_them + i + 8)),  vld1q_s16(sub1_them + i + 8));
        int16x8_t v2 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 16), vld1q_s16(add_them + i + 16)), vld1q_s16(sub0_them + i + 16)), vld1q_s16(sub1_them + i + 16));
        int16x8_t v3 = vsubq_s16(vsubq_s16(vaddq_s16(vld1q_s16(prev_them + i + 24), vld1q_s16(add_them + i + 24)), vld1q_s16(sub0_them + i + 24)), vld1q_s16(sub1_them + i + 24));
        vst1q_s16(curr_them + i + 0,  v0);
        vst1q_s16(curr_them + i + 8,  v1);
        vst1q_s16(curr_them + i + 16, v2);
        vst1q_s16(curr_them + i + 24, v3);
        bitset[bi++] = nnue_deep_pack32_neon(v0, v1, v2, v3, x1 + NNUE_HIDDEN_SIZE + i, vmask8);
    }
#endif
    return nnue_deep_l1_to_out_neon(x1, bitset, bucket);
}
#endif

#if defined(NNUE_HAVE_AVX2_DISPATCH)
NNUE_AVX2_FN
static inline int32_t nnue_forward_deep_avx2(const int16_t *NNUE_RESTRICT us,
                                             const int16_t *NNUE_RESTRICT them, int bucket) {
    ALIGN64 int8_t x1[NNUE_OUT_DIM];
    const __m256i zero = _mm256_setzero_si256();
    const __m256i maxv = _mm256_set1_epi16(NNUE_QA);
    const int16_t *views[2] = { us, them };
#if NNUE_PAIRWISE
    for (int v = 0; v < 2; v++) {
        const __m256i *in_lo = (const __m256i *)views[v];
        const __m256i *in_hi = (const __m256i *)(views[v] + NNUE_HALF_HIDDEN);
        __m256i *out = (__m256i *)(x1 + v * NNUE_HALF_HIDDEN);
        for (int i = 0; i < NNUE_HALF_HIDDEN / 32; i++) {
            __m256i l0 = _mm256_min_epi16(_mm256_max_epi16(in_lo[2 * i],     zero), maxv);
            __m256i l1 = _mm256_min_epi16(_mm256_max_epi16(in_lo[2 * i + 1], zero), maxv);
            __m256i h0 = _mm256_min_epi16(_mm256_max_epi16(in_hi[2 * i],     zero), maxv);
            __m256i h1 = _mm256_min_epi16(_mm256_max_epi16(in_hi[2 * i + 1], zero), maxv);
            __m256i s0 = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(l0, h0), _mm256_set1_epi16(256)), 9);
            __m256i s1 = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(l1, h1), _mm256_set1_epi16(256)), 9);
            out[i] = _mm256_permute4x64_epi64(_mm256_packus_epi16(s0, s1), 0xD8);
        }
    }
#else
    for (int v = 0; v < 2; v++) {
        const __m256i *in = (const __m256i *)views[v];
        __m256i *out = (__m256i *)(x1 + v * NNUE_HIDDEN_SIZE);
        for (int i = 0; i < NNUE_HIDDEN_SIZE / 32; i++) {
            __m256i u0 = _mm256_min_epi16(_mm256_max_epi16(in[2 * i],     zero), maxv);
            __m256i u1 = _mm256_min_epi16(_mm256_max_epi16(in[2 * i + 1], zero), maxv);
            __m256i s0 = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(u0, u0), _mm256_set1_epi16(256)), 9);
            __m256i s1 = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(u1, u1), _mm256_set1_epi16(256)), 9);
            out[i] = _mm256_permute4x64_epi64(_mm256_packus_epi16(s0, s1), 0xD8);
        }
    }
#endif

    ALIGN64 uint16_t nnz[NNUE_L1_CHUNKS];
    const __m256i *in32v = (const __m256i *)x1;
    const __m128i vinc = _mm_set1_epi16(8);
    __m128i vbase = _mm_setzero_si128();
    int count = 0;
    for (int i = 0; i < NNUE_L1_CHUNKS / 8; i++) {
        uint32_t m = (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(in32v[i], zero)));
        __m128i offs = _mm_loadu_si128((const __m128i *)s_nnue_nnz_lookup[m & 0xFFu]);
        _mm_storeu_si128((__m128i *)(nnz + count), _mm_add_epi16(vbase, offs));
        count += __builtin_popcount(m & 0xFFu);
        vbase = _mm_add_epi16(vbase, vinc);
    }

    const int32_t *in32 = (const int32_t *)x1;
    __m256i r0 = _mm256_load_si256((const __m256i *)(g_weights->l1_b[bucket] + 0));
    __m256i r1 = _mm256_load_si256((const __m256i *)(g_weights->l1_b[bucket] + 8));
    const __m256i ones = _mm256_set1_epi16(1);
    for (int t = 0; t < count; t++) {
        uint16_t idx = nnz[t];
        __m256i f = _mm256_set1_epi32(in32[idx]);
        const __m256i *wp = (const __m256i *)g_weights->l1_w[bucket][idx];
        r0 = _mm256_add_epi32(r0, _mm256_madd_epi16(_mm256_maddubs_epi16(f, wp[0]), ones));
        r1 = _mm256_add_epi32(r1, _mm256_madd_epi16(_mm256_maddubs_epi16(f, wp[1]), ones));
    }

    ALIGN64 int32_t z2_q[NNUE_L2_SIZE];
    _mm256_store_si256((__m256i *)(z2_q + 0), _mm256_srai_epi32(r0, 7));
    _mm256_store_si256((__m256i *)(z2_q + 8), _mm256_srai_epi32(r1, 7));
    return nnue_deep_head_tail_scalar(z2_q, bucket);
}
#endif

#if defined(NNUE_USE_AVX512)
NNUE_AVX512_FN
static inline int32_t nnue_forward_deep_avx512(const int16_t *NNUE_RESTRICT us,
                                               const int16_t *NNUE_RESTRICT them, int bucket) {
    ALIGN64 int8_t x1[NNUE_OUT_DIM];
    const __m512i zero = _mm512_setzero_si512();
    const __m512i maxv = _mm512_set1_epi16(NNUE_QA);
    const int16_t *views[2] = { us, them };
#if NNUE_PAIRWISE
    for (int v = 0; v < 2; v++) {
        const __m512i *in_lo = (const __m512i *)views[v];
        const __m512i *in_hi = (const __m512i *)(views[v] + NNUE_HALF_HIDDEN);
        __m512i *out = (__m512i *)(x1 + v * NNUE_HALF_HIDDEN);
        for (int i = 0; i < NNUE_HALF_HIDDEN / 64; i++) {
            __m512i l0 = _mm512_min_epi16(_mm512_max_epi16(in_lo[2 * i],     zero), maxv);
            __m512i l1 = _mm512_min_epi16(_mm512_max_epi16(in_lo[2 * i + 1], zero), maxv);
            __m512i h0 = _mm512_min_epi16(_mm512_max_epi16(in_hi[2 * i],     zero), maxv);
            __m512i h1 = _mm512_min_epi16(_mm512_max_epi16(in_hi[2 * i + 1], zero), maxv);
            __m512i s0 = _mm512_srli_epi16(_mm512_add_epi16(_mm512_mullo_epi16(l0, h0), _mm512_set1_epi16(256)), 9);
            __m512i s1 = _mm512_srli_epi16(_mm512_add_epi16(_mm512_mullo_epi16(l1, h1), _mm512_set1_epi16(256)), 9);
            __m512i pk = _mm512_packus_epi16(s0, s1);
            out[i] = _mm512_permutexvar_epi64(_mm512_setr_epi64(0, 2, 4, 6, 1, 3, 5, 7), pk);
        }
    }
#else
    for (int v = 0; v < 2; v++) {
        const __m512i *in = (const __m512i *)views[v];
        __m512i *out = (__m512i *)(x1 + v * NNUE_HIDDEN_SIZE);
        for (int i = 0; i < NNUE_HIDDEN_SIZE / 64; i++) {
            __m512i u0 = _mm512_min_epi16(_mm512_max_epi16(in[2 * i],     zero), maxv);
            __m512i u1 = _mm512_min_epi16(_mm512_max_epi16(in[2 * i + 1], zero), maxv);
            __m512i s0 = _mm512_srli_epi16(_mm512_add_epi16(_mm512_mullo_epi16(u0, u0), _mm512_set1_epi16(256)), 9);
            __m512i s1 = _mm512_srli_epi16(_mm512_add_epi16(_mm512_mullo_epi16(u1, u1), _mm512_set1_epi16(256)), 9);
            __m512i pk = _mm512_packus_epi16(s0, s1);
            out[i] = _mm512_permutexvar_epi64(_mm512_setr_epi64(0, 2, 4, 6, 1, 3, 5, 7), pk);
        }
    }
#endif

    ALIGN64 uint16_t nnz[NNUE_L1_CHUNKS];
    const __m512i *in32v = (const __m512i *)x1;
    const __m128i vinc = _mm_set1_epi16(8);
    __m128i vbase = _mm_setzero_si128();
    int count = 0;
    for (int i = 0; i < NNUE_L1_CHUNKS / 16; i++) {
        uint32_t m = (uint32_t)_mm512_cmpgt_epi32_mask(in32v[i], zero);
        for (int j = 0; j < 2; j++) {
            uint32_t b8 = (m >> (j * 8)) & 0xFFu;
            __m128i offs = _mm_loadu_si128((const __m128i *)s_nnue_nnz_lookup[b8]);
            _mm_storeu_si128((__m128i *)(nnz + count), _mm_add_epi16(vbase, offs));
            count += __builtin_popcount(b8);
            vbase = _mm_add_epi16(vbase, vinc);
        }
    }

    const int32_t *in32 = (const int32_t *)x1;
    __m512i regs = _mm512_load_si512((const __m512i *)g_weights->l1_b[bucket]);
    const __m512i ones = _mm512_set1_epi16(1);
    for (int t = 0; t < count; t++) {
        uint16_t idx = nnz[t];
        __m512i f = _mm512_set1_epi32(in32[idx]);
        __m512i w = _mm512_load_si512((const __m512i *)g_weights->l1_w[bucket][idx]);
        regs = _mm512_add_epi32(regs, _mm512_madd_epi16(_mm512_maddubs_epi16(f, w), ones));
    }

    ALIGN64 int32_t z2_q[NNUE_L2_SIZE];
    _mm512_store_si512((__m512i *)z2_q, _mm512_srai_epi32(regs, 7));
    return nnue_deep_head_tail_scalar(z2_q, bucket);
}
#endif
#endif /* NNUE_DEEP */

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
#if !NNUE_DEEP
static nnue_acc_1add_1sub_fwd_fn s_acc_1add_1sub_fwd = nnue_acc_1add_1sub_forward_scalar;
static nnue_acc_1add_2sub_fwd_fn s_acc_1add_2sub_fwd = nnue_acc_1add_2sub_forward_scalar;
static nnue_forward_fn          s_forward          = nnue_forward_scalar;
#else
static nnue_forward_fn          s_forward          = nnue_forward_deep_scalar;
#endif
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

#if !NNUE_DEEP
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
#endif /* !NNUE_DEEP */

static inline int32_t nnue_forward(const int16_t *NNUE_RESTRICT us,
                                   const int16_t *NNUE_RESTRICT them, int bucket) {
#if NNUE_DEEP
#if defined(UNIVERSAL_BUILD)
    return s_forward(us, them, bucket);
#elif defined(NNUE_USE_AVX512)
    return nnue_forward_deep_avx512(us, them, bucket);
#elif defined(NNUE_USE_NEON)
    return nnue_forward_deep_neon(us, them, bucket);
#else
#if defined(NNUE_HAVE_AVX2_DISPATCH)
    if (cpu_supports_avx2()) return nnue_forward_deep_avx2(us, them, bucket);
#endif
    return nnue_forward_deep_scalar(us, them, bucket);
#endif
#else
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

void nnue_refresh_accumulator(S_BOARD *pos) {
    if (!nnue_loaded || !pos->search) return;
    int ply = pos->ply;
    /* Plies outside the stack are evaluated fresh by nnue_eval; writing them
     * into the last slot (as before) could leave a wrong accumulator marked
     * as computed for the position that really lives at MAXDEPTH - 1. */
    if (ply < 0 || ply >= MAXDEPTH) return;
    if (ply == 0) pos->search->accIdx[0] = 0;
    NNUE_Accumulator *acc = &pos->search->nnue_accumulators[pos->search->accIdx[ply]];
    nnue_refresh_both(pos,
                      acc->accumulation[WHITE],
                      acc->accumulation[BLACK],
                      &acc->flip[WHITE],
                      &acc->flip[BLACK],
                      &acc->bucket[WHITE],
                      &acc->bucket[BLACK]);
    acc->computed[WHITE] = 1;
    acc->computed[BLACK] = 1;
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

#if !NNUE_DEEP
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
#elif NNUE_DEEP && defined(NNUE_USE_NEON) && !defined(UNIVERSAL_BUILD)
    /* Hot 1-ply fused update + pack + bitset + deep forward pass on NEON */
    if (ply > 0) {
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
                return nnue_acc_1add_1sub_forward_deep_neon(
                    curAcc->accumulation[stm], prevAcc->accumulation[stm],
                    nnue_ft_row(stm, dp->piece_add[0], dp->to[0], f_us, b_us),
                    nnue_ft_row(stm, dp->piece_remove[0], dp->from[0], f_us, b_us),
                    curAcc->accumulation[other], prevAcc->accumulation[other],
                    nnue_ft_row(other, dp->piece_add[0], dp->to[0], f_th, b_th),
                    nnue_ft_row(other, dp->piece_remove[0], dp->from[0], f_th, b_th),
                    bucket);
            } else {
                return nnue_acc_1add_2sub_forward_deep_neon(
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
#endif /* !NNUE_DEEP */

    nnue_update_accumulators_to_ply(pos, ply);

    return nnue_forward(curAcc->accumulation[stm], curAcc->accumulation[other], bucket);
}

/* ── Weight Loading & Initialization ─────────────────────────────────────── */
static void *nnue_aligned_alloc(size_t align, size_t size) {
    return goob_aligned_alloc(align, size);
}

static void nnue_aligned_free(void *p) {
    goob_aligned_free(p);
}

typedef struct {
    uint32_t version;
    uint32_t mirror;
    uint32_t pairwise;
    uint32_t deep;
    uint32_t l2_size;
    uint32_t l3_size;
    uint32_t king_buckets;
    uint32_t hidden_size;
    uint32_t output_buckets;
    int      tagged;
} NNUE_TrailerInfo;

static void nnue_parse_trailer(const unsigned char *buf, size_t len, NNUE_TrailerInfo *info) {
    info->tagged         = 0;
    info->version        = 1;
    info->mirror         = 0;
    info->pairwise       = 0;
    info->deep           = 0;
    info->l2_size        = 0;
    info->l3_size        = 0;
    info->king_buckets   = 1;
    info->hidden_size    = 1024;
    info->output_buckets = 8;
    if (len >= NNUE_BULLET_PADDING && memcmp(buf, "GOOBNNUE", 8) == 0) {
        uint32_t fields[5];
        memcpy(fields, buf + 8, sizeof(fields));
        info->tagged         = 1;
        info->version        = fields[0];
        info->mirror         = fields[1] & 1u;
        info->pairwise       = (info->version >= 3) ? ((fields[1] >> 1) & 1u) : 0u;
        info->deep           = (info->version >= 4) ? ((fields[1] >> 2) & 1u) : 0u;
        info->king_buckets   = fields[2];
        info->hidden_size    = fields[3];
        info->output_buckets = fields[4];
        if (info->version >= 4) {
            uint16_t dims[2];
            memcpy(dims, buf + 28, sizeof(dims));
            info->l2_size = dims[0];
            info->l3_size = dims[1];
        }
    }
}

static int nnue_validate_trailer(const unsigned char *buf, size_t len, const char *opened) {
    NNUE_TrailerInfo info;
    nnue_parse_trailer(buf, len, &info);
    int mismatch = (info.mirror != (uint32_t)NNUE_MIRROR ||
                    info.pairwise != (uint32_t)NNUE_PAIRWISE ||
                    info.deep != (uint32_t)NNUE_DEEP ||
                    info.king_buckets != (uint32_t)NNUE_KING_BUCKETS ||
                    info.hidden_size != (uint32_t)NNUE_HIDDEN_SIZE ||
                    info.output_buckets != (uint32_t)NNUE_OUTPUT_BUCKETS);
#if NNUE_DEEP
    if (info.l2_size != (uint32_t)NNUE_L2_SIZE || info.l3_size != (uint32_t)NNUE_L3_SIZE) mismatch = 1;
#endif
    if (mismatch) {
        printf("info string NNUE error: architecture mismatch in '%s': "
               "expected (mirror=%d, pairwise=%d, deep=%d, king_buckets=%d, hidden=%d, out_buckets=%d), "
               "found %s (mirror=%u, pairwise=%u, deep=%u, l2=%u, l3=%u, king_buckets=%u, hidden=%u, out_buckets=%u)\n",
               opened,
               NNUE_MIRROR, NNUE_PAIRWISE, NNUE_DEEP, NNUE_KING_BUCKETS, NNUE_HIDDEN_SIZE, NNUE_OUTPUT_BUCKETS,
               info.tagged ? "GOOBNNUE tag" : "legacy/untagged",
               info.mirror, info.pairwise, info.deep, info.l2_size, info.l3_size,
               info.king_buckets, info.hidden_size, info.output_buckets);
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
            w = (NNUE_Weights *)nnue_aligned_alloc(64, sizeof(NNUE_Weights));
            if (!w) {
                fclose(f);
                return 0;
            }

#if NNUE_DEEP
            size_t got_bytes = 0;
            got_bytes += fread(w->ft_w, 1, sizeof(w->ft_w), f);
            got_bytes += fread(w->ft_b, 1, sizeof(w->ft_b), f);
            got_bytes += fread(w->l1_w, 1, sizeof(w->l1_w), f);
            got_bytes += fread(w->l1_b, 1, sizeof(w->l1_b), f);
            got_bytes += fread(w->l2_w, 1, sizeof(w->l2_w), f);
            got_bytes += fread(w->l2_b, 1, sizeof(w->l2_b), f);
            got_bytes += fread(w->l3_w, 1, sizeof(w->l3_w), f);
            got_bytes += fread(w->l3_b, 1, sizeof(w->l3_b), f);
            int read_ok = (got_bytes == NNUE_DEEP_PAYLOAD_BYTES);
#else
            size_t read = 0;
            read += fread(w->ft_w, sizeof(int16_t), NNUE_FT_SIZE * NNUE_HIDDEN_SIZE, f);
            read += fread(w->ft_b, sizeof(int16_t), NNUE_HIDDEN_SIZE, f);
            read += fread(w->out_w, sizeof(int16_t), NNUE_OUTPUT_BUCKETS * NNUE_OUT_DIM, f);
            read += fread(w->out_b, sizeof(int16_t), NNUE_OUTPUT_BUCKETS, f);
            int read_ok = (read == (size_t)NNUE_TOTAL_SHORTS);
#endif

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

            if (!read_ok) {
                printf("info string NNUE load failed in '%s'\n", opened);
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
#if NNUE_DEEP
        size_t payload_bytes = NNUE_DEEP_PAYLOAD_BYTES;
#else
        size_t payload_bytes = (size_t)NNUE_TOTAL_SHORTS * sizeof(int16_t);
#endif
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
#if NNUE_DEEP
    nnue_init_nnz_lookup();
#else
    for (int b = 0; b < NNUE_OUTPUT_BUCKETS; b++) {
        for (int i = 0; i < NNUE_OUT_DIM; i++) {
            int v = w->out_w[b][i];
            if (v < 0) v = -v;
            if (v > max_abs_out) max_abs_out = v;
        }
    }
#endif

    nnue_init_piece_offset();

    NNUE_Weights *old = g_weights;
    g_weights = w;
#if NNUE_DEEP
    g_out_needs_exact = 0;
#else
    g_out_needs_exact = max_abs_out > NNUE_FAST_OUT_W_LIMIT;
#endif
    nnue_loaded = 1;
    nnue_clear_caches();
#if defined(UNIVERSAL_BUILD)
    if (g_cpu_tier == ARCH_AVX512) {
        s_acc_apply         = nnue_acc_apply_avx512;
        s_acc_apply_finny   = nnue_acc_apply_finny_avx512;
        s_acc_1add_1sub     = nnue_acc_1add_1sub_avx512;
        s_acc_1add_2sub     = nnue_acc_1add_2sub_avx512;
#if NNUE_DEEP
        s_forward           = nnue_forward_deep_avx512;
#else
        s_acc_1add_1sub_fwd = nnue_acc_1add_1sub_forward_avx512;
        s_acc_1add_2sub_fwd = nnue_acc_1add_2sub_forward_avx512;
        s_forward           = g_out_needs_exact ? nnue_forward_exact_avx512 : nnue_forward_avx512;
#endif
    } else if (g_cpu_tier == ARCH_AVX2 || g_cpu_tier == ARCH_AVX2_BMI2) {
        s_acc_apply         = nnue_acc_apply_avx2;
        s_acc_apply_finny   = nnue_acc_apply_finny_avx2;
        s_acc_1add_1sub     = nnue_acc_1add_1sub_avx2;
        s_acc_1add_2sub     = nnue_acc_1add_2sub_avx2;
#if NNUE_DEEP
        s_forward           = nnue_forward_deep_avx2;
#else
        s_acc_1add_1sub_fwd = nnue_acc_1add_1sub_forward_avx2;
        s_acc_1add_2sub_fwd = nnue_acc_1add_2sub_forward_avx2;
        s_forward           = g_out_needs_exact ? nnue_forward_exact_avx2 : nnue_forward_avx2;
#endif
    } else {
        s_acc_apply         = nnue_acc_apply_scalar;
        s_acc_apply_finny   = nnue_acc_apply_finny_scalar;
        s_acc_1add_1sub     = nnue_acc_1add_1sub_scalar;
        s_acc_1add_2sub     = nnue_acc_1add_2sub_scalar;
#if NNUE_DEEP
        s_forward           = nnue_forward_deep_scalar;
#else
        s_acc_1add_1sub_fwd = nnue_acc_1add_1sub_forward_scalar;
        s_acc_1add_2sub_fwd = nnue_acc_1add_2sub_forward_scalar;
        s_forward           = nnue_forward_scalar;
#endif
    }
#endif
    if (old) nnue_aligned_free(old);

    printf("info string NNUE: loaded %s (mirror=%d, pairwise=%d, deep=%d, king_buckets=%d, hidden=%d)\n",
           opened, NNUE_MIRROR, NNUE_PAIRWISE, NNUE_DEEP, NNUE_KING_BUCKETS, NNUE_HIDDEN_SIZE);
    if (g_out_needs_exact) {
        printf("info string NNUE: output weights reach %d (fast kernel needs <= %d); "
               "using the exact kernel. Retrain with weight clipping for full speed.\n",
               max_abs_out, NNUE_FAST_OUT_W_LIMIT);
    }
    fflush(stdout);
    return 1;
}


#endif /* NNUE_IMPLEMENTATION */
