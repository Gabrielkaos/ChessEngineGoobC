// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes

// reorder_neurons: groups co-active feature-transformer neurons of a deep
// (GOOBNNUE v4) net so the sparse L1 matmul visits fewer 4-byte chunks.
//
//   reorder_neurons <in.bin> <out.bin> <records.bin> [more records ...]
//                   [--positions N] [--swaps N] [--seed N]
//
// Neuron order carries no information, so permuting the transformer columns
// and the matching L1 weights gives a net with bit-identical evaluations.
// The result depends only on the inputs and the seed. The input net and the
// record files are opened read-only and an existing <out.bin> is never
// overwritten.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

#pragma pack(push, 1)
struct Record { uint8_t board[64]; uint8_t stm; int16_t eval; uint8_t flags; };
struct Trailer {
    char magic[8];
    uint32_t version, flags, king_buckets, hidden, output_buckets;
    uint16_t l2, l3;
    uint8_t reserved[16];
};
#pragma pack(pop)
static_assert(sizeof(Record) == 68, "record must be 68 bytes");
static_assert(sizeof(Trailer) == 48, "trailer must be 48 bytes");

static const int CHUNK = 4;

// Same bucket maps as metal_trainer.mm and src/nnue_loader.h.
static const uint8_t KB4[64] = {0,0,1,1,1,1,0,0, 2,2,2,2,2,2,2,2,
    3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3, 3,3,3,3,3,3,3,3};
static const uint8_t KB8[64] = {0,0,1,1,1,1,0,0, 2,2,3,3,3,3,2,2,
    4,4,4,4,4,4,4,4, 5,5,5,5,5,5,5,5, 6,6,6,6,6,6,6,6, 6,6,6,6,6,6,6,6, 7,7,7,7,7,7,7,7, 7,7,7,7,7,7,7,7};

[[noreturn]] static void die(const std::string &msg) {
    std::fprintf(stderr, "FATAL: %s\n", msg.c_str());
    std::exit(1);
}

static uint64_t parse_num(const char *s) {
    char *end = nullptr;
    uint64_t v = std::strtoull(s, &end, 10);
    if (!*s || *end) die(std::string("not a number: ") + s);
    return v;
}

int main(int argc, char **argv) {
    std::vector<std::string> paths;
    uint64_t n_pos = 12000, n_swaps = 6000000, seed = 1;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--positions" && i + 1 < argc) n_pos = parse_num(argv[++i]);
        else if (a == "--swaps" && i + 1 < argc) n_swaps = parse_num(argv[++i]);
        else if (a == "--seed" && i + 1 < argc) seed = parse_num(argv[++i]);
        else if (a.rfind("--", 0) == 0) die("unknown option " + a);
        else paths.push_back(a);
    }
    if (paths.size() < 3) die("usage: reorder_neurons <in.bin> <out.bin> <records.bin>... [--positions N] [--swaps N] [--seed N]");
    if (access(paths[1].c_str(), F_OK) == 0) die("output already exists: " + paths[1]);

    // ---- load the net ----
    FILE *f = std::fopen(paths[0].c_str(), "rb");
    if (!f) die("cannot open " + paths[0]);
    std::vector<uint8_t> net;
    uint8_t buf[1 << 16];
    for (size_t r; (r = std::fread(buf, 1, sizeof buf, f)) > 0;) net.insert(net.end(), buf, buf + r);
    std::fclose(f);
    if (net.size() < sizeof(Trailer)) die("net is too small");
    Trailer t;
    std::memcpy(&t, net.data() + net.size() - sizeof t, sizeof t);
    if (std::memcmp(t.magic, "GOOBNNUE", 8) != 0 || t.version != 4 || !(t.flags & 4)) die("not a GOOBNNUE v4 deep net");
    const bool mirror = t.flags & 1, pairwise = t.flags & 2;
    const int L1 = (int)t.hidden, K = (int)t.king_buckets, L2 = (int)t.l2, OB = (int)t.output_buckets;
    if (L1 <= 0 || L1 % 8 || (K != 1 && K != 4 && K != 8) || L2 <= 0 || OB != 8) die("unsupported net dimensions");
    const int units = pairwise ? L1 / 2 : L1;           // activations per perspective
    const int rows = K * 768;
    const size_t l1w_off = (size_t)(rows + 1) * L1 * 2; // after ft_w and ft_b
    const size_t l1w_bytes = (size_t)OB * 2 * units * L2;
    if (net.size() < l1w_off + l1w_bytes + sizeof(Trailer)) die("net is truncated");
    std::vector<int16_t> ft((size_t)(rows + 1) * L1);
    std::memcpy(ft.data(), net.data(), ft.size() * 2);

    // ---- record which neurons are active, one bit per perspective sample ----
    std::mt19937_64 rng(seed);
    std::vector<Record> recs;
    const size_t n_files = paths.size() - 2, per_file = n_pos / n_files;
    for (size_t k = 2; k < paths.size(); k++) {
        FILE *rf = std::fopen(paths[k].c_str(), "rb");
        if (!rf) die("cannot open " + paths[k]);
        fseeko(rf, 0, SEEK_END);
        uint64_t total = (uint64_t)ftello(rf) / sizeof(Record);
        if (!total) die("no records in " + paths[k]);
        for (size_t i = 0; i < per_file; i++) {
            Record r;
            fseeko(rf, (off_t)((rng() % total) * sizeof(Record)), SEEK_SET);
            if (std::fread(&r, sizeof r, 1, rf) != 1) die("short read in " + paths[k]);
            recs.push_back(r);
        }
        std::fclose(rf);
    }
    std::shuffle(recs.begin(), recs.end(), rng);
    recs.resize(recs.size() / 32 * 32);                 // whole 64-bit words of samples
    const int words = (int)(recs.size() * 2 / 64);
    const int train = words * 7 / 10;                   // the rest is held out
    if (train < 1 || words - train < 1) die("too few positions");

    std::vector<uint64_t> act((size_t)units * words, 0);
    std::vector<int32_t> acc(L1);
    for (size_t p = 0; p < recs.size(); p++) {
        int king[2] = {0, 0};
        for (int s = 0; s < 64; s++) {
            if (recs[p].board[s] > 12) die("invalid piece code in records");
            if (recs[p].board[s] == 6) king[0] = s;
            if (recs[p].board[s] == 12) king[1] = s ^ 56;
        }
        for (int c = 0; c < 2; c++) {
            const int flip = (mirror && (king[c] & 7) >= 4) ? 7 : 0;
            const int bkt = K == 1 ? 0 : K == 4 ? KB4[king[c]] : KB8[king[c]];
            const int16_t *bias = &ft[(size_t)rows * L1];
            for (int i = 0; i < L1; i++) acc[i] = bias[i];
            for (int s = 0; s < 64; s++) {
                int x = recs[p].board[s];
                if (!x) continue;
                int feat = bkt * 768 + (((x - 1) / 6) ^ c) * 384 + ((x - 1) % 6) * 64 + ((c ? s ^ 56 : s) ^ flip);
                const int16_t *w = &ft[(size_t)feat * L1];
                for (int i = 0; i < L1; i++) acc[i] += w[i];
            }
            for (int i = 0; i < L1; i++) acc[i] = std::min(255, std::max(0, acc[i]));
            const size_t bit = p * 2 + c;
            for (int i = 0; i < units; i++)
                if ((acc[i] * (pairwise ? acc[i + units] : acc[i]) + 256) >> 9)
                    act[(size_t)i * words + (bit >> 6)] |= 1ULL << (bit & 63);
        }
    }

    auto row = [&](int u) { return &act[(size_t)u * words]; };
    auto cost = [&](const int *q, int lo, int hi) {
        const uint64_t *a = row(q[0]), *b = row(q[1]), *c = row(q[2]), *d = row(q[3]);
        long n = 0;
        for (int w = lo; w < hi; w++) n += __builtin_popcountll(a[w] | b[w] | c[w] | d[w]);
        return n;
    };
    auto density = [&](const std::vector<int> &o) {
        long n = 0;
        for (int j = 0; j < units; j += CHUNK) n += cost(&o[j], train, words);
        return (double)n / ((double)(words - train) * 64 * (units / CHUNK));
    };

    // ---- greedy grouping, then random pair swaps, on the training part ----
    std::vector<int> order(units), res;
    std::iota(order.begin(), order.end(), 0);
    const double before = density(order);
    std::vector<long> freq(units, 0);
    for (int i = 0; i < units; i++)
        for (int w = 0; w < train; w++) freq[i] += __builtin_popcountll(row(i)[w]);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return freq[a] > freq[b]; });
    std::vector<char> used(units, 0);
    std::vector<uint64_t> join(train);
    for (int s : order) {
        if (used[s]) continue;
        used[s] = 1;
        res.push_back(s);
        std::copy(row(s), row(s) + train, join.begin());
        for (int k = 1; k < CHUNK; k++) {
            long best = std::numeric_limits<long>::max();
            int pick = -1;
            for (int j = 0; j < units; j++) {
                if (used[j]) continue;
                long add = 0;
                for (int w = 0; w < train; w++) add += __builtin_popcountll(row(j)[w] & ~join[w]);
                if (2 * add - freq[j] < best) { best = 2 * add - freq[j]; pick = j; }
            }
            used[pick] = 1;
            res.push_back(pick);
            for (int w = 0; w < train; w++) join[w] |= row(pick)[w];
        }
    }
    std::vector<long> gc(units / CHUNK);
    for (int g = 0; g < units / CHUNK; g++) gc[g] = cost(&res[g * CHUNK], 0, train);
    for (uint64_t it = 0; it < n_swaps; it++) {
        int x = (int)(rng() % units), y = (int)(rng() % units), gx = x / CHUNK, gy = y / CHUNK;
        if (gx == gy) continue;
        std::swap(res[x], res[y]);
        long cx = cost(&res[gx * CHUNK], 0, train), cy = cost(&res[gy * CHUNK], 0, train);
        if (cx + cy < gc[gx] + gc[gy]) { gc[gx] = cx; gc[gy] = cy; }
        else std::swap(res[x], res[y]);
    }

    // ---- permute transformer columns and the matching L1 weights ----
    std::vector<uint8_t> out = net;
    std::vector<int> col(L1);
    for (int i = 0; i < units; i++) {
        col[i] = res[i];
        if (pairwise) col[i + units] = res[i] + units;
    }
    for (int r = 0; r <= rows; r++)
        for (int i = 0; i < L1; i++)
            std::memcpy(&out[((size_t)r * L1 + i) * 2], &ft[(size_t)r * L1 + col[i]], 2);
    // l1_w[bucket][chunk][L2][4]; chunks cover the side to move, then the opponent
    auto l1w = [&](int b, int input, int j) {
        return l1w_off + (((size_t)b * (2 * units / CHUNK) + input / CHUNK) * L2 + j) * CHUNK + input % CHUNK;
    };
    for (int b = 0; b < OB; b++)
        for (int side = 0; side < 2; side++)
            for (int i = 0; i < units; i++)
                for (int j = 0; j < L2; j++)
                    out[l1w(b, side * units + i, j)] = net[l1w(b, side * units + res[i], j)];

    int fd = open(paths[1].c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) die("cannot create " + paths[1]);
    FILE *of = fdopen(fd, "wb");
    if (!of || std::fwrite(out.data(), 1, out.size(), of) != out.size() || std::fclose(of) != 0) die("write failed: " + paths[1]);

    const double after = density(res);
    std::printf("L1=%d K=%d %s | %zu positions, seed %llu\n", L1, K, pairwise ? "pairwise" : "SCReLU", recs.size(), (unsigned long long)seed);
    std::printf("held-out active chunks: %.2f%% -> %.2f%% (%.1f%% fewer)\nwrote %s\n",
                100 * before, 100 * after, 100 * (1 - after / before), paths[1].c_str());
    return 0;
}
