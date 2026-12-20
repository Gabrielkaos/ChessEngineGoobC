// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#include "defs.h"
#include "board.h"
#include "init.h"
#include "cpu.h"
#include "nnue_loader.h"

#pragma pack(push, 1)
typedef struct {
    uint8_t board[64];
    uint8_t stm;
    int16_t eval;
    uint8_t flags;
} BinaryRecord;
#pragma pack(pop)

static inline int code_to_piece(uint8_t c) {
    if (c == 0) return EMPTY;
    if (c <= 6) return c;              /* wP..wK (1..6) */
    if (c <= 12) return 8 + (c - 6);   /* bP..bK (9..14) */
    return EMPTY;
}

static void audit_file(S_BOARD *pos, const char *path, uint64_t max_recs) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "Failed to open %s\n", path);
        return;
    }
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint64_t total = (uint64_t)(fsize / (long)sizeof(BinaryRecord));
    if (max_recs > 0 && max_recs < total) total = max_recs;

    uint64_t count = 0;
    double sum_abs_rec = 0.0;
    double sum_abs_nnue = 0.0;
    double sum_xy = 0.0;
    double sum_xx = 0.0;
    double sum_yy = 0.0;
    double sum_abs_diff = 0.0;

    const size_t CHUNK = 4096;
    BinaryRecord *buf = (BinaryRecord *)malloc(CHUNK * sizeof(BinaryRecord));
    uint64_t read_total = 0;

    while (read_total < total) {
        size_t want = (size_t)((total - read_total < CHUNK) ? (total - read_total) : CHUNK);
        size_t got = fread(buf, sizeof(BinaryRecord), want, f);
        if (got == 0) break;
        read_total += got;

        for (size_t i = 0; i < got; i++) {
            const BinaryRecord *r = &buf[i];
            if (r->flags & 1) continue; /* skip mate */
            int cp_stm = (r->stm == 0) ? (int)r->eval : -(int)r->eval;
            if (abs(cp_stm) >= 1500) continue;

            memset(pos->byTypeBB, 0, sizeof(pos->byTypeBB));
            memset(pos->byColorBB, 0, sizeof(pos->byColorBB));
            pos->kingSq[WHITE] = NO_SQ;
            pos->kingSq[BLACK] = NO_SQ;
            int wk = 0, bk = 0;
            for (int sq = 0; sq < 64; sq++) {
                int p = code_to_piece(r->board[sq]);
                pos->pieces[sq] = p;
                if (p != EMPTY) {
                    int col = COLOR_OF(p);
                    int pt = TYPE_OF(p);
                    U64 mask = 1ULL << sq;
                    pos->byColorBB[col] |= mask;
                    pos->byTypeBB[pt] |= mask;
                    if (pt == KING) {
                        pos->kingSq[col] = (uint8_t)sq;
                        if (col == WHITE) wk++; else bk++;
                    }
                }
            }
            if (wk != 1 || bk != 1) continue;
            pos->byTypeBB[ALL_PIECES] = pos->byColorBB[WHITE] | pos->byColorBB[BLACK];
            pos->side = r->stm;
            pos->ply = 0;

            int nnue_cp = nnue_eval(pos);
            double x = (double)cp_stm;
            double y = (double)nnue_cp;

            sum_abs_rec += fabs(x);
            sum_abs_nnue += fabs(y);
            sum_xy += x * y;
            sum_xx += x * x;
            sum_yy += y * y;
            sum_abs_diff += fabs(y - x);
            count++;
        }
    }

    free(buf);
    fclose(f);

    double mean_rec = sum_abs_rec / (count ? count : 1);
    double mean_nnue = sum_abs_nnue / (count ? count : 1);
    double ols_slope = sum_xy / (sum_xx > 0 ? sum_xx : 1.0);
    double abs_ratio = mean_nnue / (mean_rec > 0 ? mean_rec : 1.0);
    double corr = sum_xy / sqrt((sum_xx > 0 ? sum_xx : 1.0) * (sum_yy > 0 ? sum_yy : 1.0));
    double mae = sum_abs_diff / (count ? count : 1);

    printf("Audit %-45s | n=%llu | mean|rec|=%.2f | mean|nnue|=%.2f | ratio=%.4f | ols_slope=%.4f | corr=%.4f | mae=%.2f\n",
           path, (unsigned long long)count, mean_rec, mean_nnue, abs_ratio, ols_slope, corr, mae);
}

int main(int argc, char **argv) {
    const char *net_path = NULL;
    uint64_t max_recs = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--net") && i + 1 < argc) {
            net_path = argv[++i];
        } else if (!strcmp(argv[i], "--max") && i + 1 < argc) {
            max_recs = strtoull(argv[++i], NULL, 10);
        }
    }

    init_cpu_features();
    AllInit();
    if (!nnue_init(net_path)) {
        fprintf(stderr, "Failed to load NNUE\n");
        return 1;
    }

    S_BOARD pos[1];
    memset(pos, 0, sizeof(S_BOARD));
    pos->search = NULL; /* force fresh uncached nnue_eval */

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--net") || !strcmp(argv[i], "--max")) {
            i++;
            continue;
        }
        audit_file(pos, argv[i], max_recs);
    }
    return 0;
}
