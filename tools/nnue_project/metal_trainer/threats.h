// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes
//
// Threat input features. Board codes: 0 empty, 1..6 white P N B R Q K, 7..12 black.
// Sets 1, 2, 4 and 6 have at most one feature per non-king piece:
//   index = code * 768 + color * 384 + pt * 64 + sq     (perspective-relative color and square)
//   code  = defended | weakest_attacker << 1             (0 pawn, 1 minor, 2 rook, 3 queen or king)
#pragma once
#include <cstdint>
#include <cstring>
#include <utility>

enum { THR_NONE = 0, THR_ATTACKED = 1, THR_ATT_DEF = 2, THR_TYPES = 3, THR_HANGING = 4, THR_FULL = 5, THR_PIECES = 6, THR_ENEMY_PAWN = 7 };

struct ThreatTables {
    uint64_t knight[64], king[64], pawn[2][64], ray[8][64];
    // full set: base[attacker][victim], offs[attacker][from], and rank of `to` among the attacks
    int32_t base[12][12]; int32_t offs[12][64]; uint64_t pseudo[12][64]; int32_t full_size;
    ThreatTables() {
        static const int dr[8] = {1, 1, 0, -1, -1, -1, 0, 1}, df[8] = {0, 1, 1, 1, 0, -1, -1, -1};
        static const int kr[8] = {2, 1, -1, -2, -2, -1, 1, 2}, kf[8] = {1, 2, 2, 1, -1, -2, -2, -1};
        std::memset(this, 0, sizeof *this);
        auto on = [](int r, int f) { return r >= 0 && r < 8 && f >= 0 && f < 8; };
        for (int s = 0; s < 64; s++) {
            int r = s >> 3, f = s & 7;
            for (int d = 0; d < 8; d++) {
                if (on(r + kr[d], f + kf[d])) knight[s] |= 1ULL << ((r + kr[d]) * 8 + f + kf[d]);
                if (on(r + dr[d], f + df[d])) king[s] |= 1ULL << ((r + dr[d]) * 8 + f + df[d]);
                for (int a = r + dr[d], b = f + df[d]; on(a, b); a += dr[d], b += df[d]) ray[d][s] |= 1ULL << (a * 8 + b);
            }
            for (int g = -1; g <= 1; g += 2) {
                if (on(r + 1, f + g)) pawn[0][s] |= 1ULL << ((r + 1) * 8 + f + g);
                if (on(r - 1, f + g)) pawn[1][s] |= 1ULL << ((r - 1) * 8 + f + g);
            }
        }
        // victims each attacker type may have (pawns only hit N and R, B and R skip Q, kings never)
        static const int ok[6][6] = {{0,1,0,1,0,0},{1,1,1,1,1,0},{1,1,1,1,0,0},{1,1,1,1,0,0},{1,1,1,1,1,0},{0,0,0,0,0,0}};
        int32_t cur = 0;
        for (int a = 0; a < 12; a++) {
            int pt = a % 6; int32_t n = 0;
            for (int s = 0; s < 64; s++) {
                uint64_t m = 0;
                if (pt == 0) m = (s >= 8 && s < 56) ? pawn[a / 6][s] : 0;
                else if (pt == 1) m = knight[s];
                else if (pt < 5) for (int d = 0; d < 8; d++) if ((d & 1) ? pt != 3 : pt != 2) m |= ray[d][s];
                pseudo[a][s] = m; offs[a][s] = n; n += __builtin_popcountll(m);
            }
            for (int v = 0; v < 12; v++) { if (ok[pt][v % 6]) { base[a][v] = cur; cur += n; } else base[a][v] = -1; }
        }
        full_size = cur;
    }
    uint64_t line(int d, int s, uint64_t occ) const {
        uint64_t r = ray[d][s], b = r & occ;
        if (b) { int x = (d == 0 || d == 1 || d == 2 || d == 7) ? __builtin_ctzll(b) : 63 - __builtin_clzll(b); r ^= ray[d][x]; }
        return r;
    }
    uint64_t att(int pt, int c, int s, uint64_t occ) const {
        switch (pt) {
            case 0: return pawn[c][s];
            case 1: return knight[s];
            case 2: return line(1, s, occ) | line(3, s, occ) | line(5, s, occ) | line(7, s, occ);
            case 3: return line(0, s, occ) | line(2, s, occ) | line(4, s, occ) | line(6, s, occ);
            case 4: return att(2, c, s, occ) | att(3, c, s, occ);
            default: return king[s];
        }
    }
};
static const ThreatTables TT;

static inline uint32_t threat_dims(int set) {
    switch (set) { case THR_ATTACKED: case THR_HANGING: case THR_PIECES: return 8 * 768; case THR_ATT_DEF: return 9 * 768;
                   case THR_TYPES: return 12 * 768; case THR_ENEMY_PAWN: return 7 * 768; case THR_FULL: return (uint32_t)TT.full_size; default: return 0; }
}
static inline uint32_t threat_max_active(int set) { return set == THR_NONE ? 0 : (set == THR_TYPES || set == THR_FULL) ? 160 : set == THR_ENEMY_PAWN ? 96 : 32; }

// White- and black-perspective indices of all active threat features. Returns the count (at most cap).
static inline int threat_features(int set, const uint8_t *board, int flip_w, int flip_b, uint16_t *w, uint16_t *b, int cap) {
    uint64_t occ = 0; int n = 0;
    for (int s = 0; s < 64; s++) if (board[s]) occ |= 1ULL << s;
    uint64_t a[2][6] = {{0}};
    for (uint64_t x = occ; x; x &= x - 1) {
        int s = __builtin_ctzll(x), p = board[s] - 1, c = p / 6, pt = p % 6;
        uint64_t m = TT.att(pt, c, s, occ);
        a[c][pt] |= m;
        if (set == THR_FULL) for (uint64_t y = m & occ; y; y &= y - 1) {
            int t = __builtin_ctzll(y), v = board[t] - 1;
            if (TT.base[p][v] < 0) continue;
            const bool mutual = pt == v % 6;
            if (mutual && s > t) continue;          // visit a mutual pair once
            auto index = [&](int pa, int from, int pv, int to) {
                if (mutual && from > to) { std::swap(pa, pv); std::swap(from, to); }    // lower square attacks, per perspective
                return (uint16_t)(TT.base[pa][pv] + TT.offs[pa][from] + __builtin_popcountll(TT.pseudo[pa][from] & ((1ULL << to) - 1)));
            };
            if (n < cap) {
                w[n] = index(p, s ^ flip_w, v, t ^ flip_w);
                b[n] = index((p + 6) % 12, (s ^ 56) ^ flip_b, (v + 6) % 12, (t ^ 56) ^ flip_b);
                n++;
            }
        }
    }
    if (set == THR_FULL) return n;
    uint64_t any[2]; for (int c = 0; c < 2; c++) any[c] = a[c][0] | a[c][1] | a[c][2] | a[c][3] | a[c][4] | a[c][5];
    for (uint64_t x = occ; x; x &= x - 1) {
        int s = __builtin_ctzll(x), p = board[s] - 1, c = p / 6, pt = p % 6, e = c ^ 1;
        if (pt == 5 || (set == THR_PIECES && pt == 0)) continue;     // set 6: attacked pieces, not pawns
        int fw = c * 384 + pt * 64 + (s ^ flip_w), fb = e * 384 + pt * 64 + ((s ^ 56) ^ flip_b);
        auto push = [&](int code) { if (n < cap) { w[n] = (uint16_t)(code * 768 + fw); b[n] = (uint16_t)(code * 768 + fb); n++; } };
        if (set == THR_TYPES) { for (int t = 0; t < 6; t++) { if (a[e][t] >> s & 1) push(t); if (a[c][t] >> s & 1) push(6 + t); } continue; }
        if (set == THR_ENEMY_PAWN) { for (int t = 0; t < 6; t++) if (a[e][t] >> s & 1) push(t); if (a[c][0] >> s & 1) push(6); continue; }
        int def = any[c] >> s & 1;
        if (!(any[e] >> s & 1)) { if (set == THR_ATT_DEF && def) push(8); continue; }
        int cls = (a[e][0] >> s & 1) ? 0 : ((a[e][1] | a[e][2]) >> s & 1) ? 1 : (a[e][3] >> s & 1) ? 2 : 3;
        static const int own[5] = {0, 1, 1, 2, 3};
        if (set == THR_HANGING && def && cls >= own[pt]) continue;
        push(def | cls << 1);
    }
    return n;
}
