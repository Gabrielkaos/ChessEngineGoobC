// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes

/*
 * Fast C++ Dataset Mixer & Out-of-Core Bucket Shuffler for GOOB NNUE 68-byte records.
 *
 * Features:
 *   - NNUE Protection guard: refuses to write into protected dirs or overwrite existing files
 *   - Repeatable --src PATH[:CAP] (file or directory of *.bin, optional random cap per source)
 *   - Repeatable --exclude PATH (excludes matching 65-byte (board[64], stm) keys)
 *   - --skip-mate (drops flags & 1) and --validate (drops corrupt board/stm/king records)
 *   - Two-pass out-of-core bucket shuffle (--buckets 256) so 200M-250M+ records
 *     are uniformly shuffled without blowing RAM.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <random>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>
#include <vector>

#pragma pack(push, 1)
struct BinaryRecord {
    uint8_t board[64];
    uint8_t stm;
    int16_t eval;
    uint8_t flags;
};
#pragma pack(pop)
static_assert(sizeof(BinaryRecord) == 68, "BinaryRecord must be 68 bytes");

static inline uint64_t hash_board_stm(const BinaryRecord &r) {
    uint64_t h = 0x9E3779B97F4A7C15ULL;
    const uint64_t *words = reinterpret_cast<const uint64_t *>(r.board);
    for (int i = 0; i < 8; i++) {
        uint64_t w;
        std::memcpy(&w, words + i, 8);
        h ^= w;
        h *= 0xBF58476D1CE4E5B9ULL;
        h ^= h >> 31;
    }
    h ^= static_cast<uint64_t>(r.stm);
    h *= 0x94D049BB133111EBULL;
    h ^= h >> 29;
    return h;
}

static inline bool is_valid_record(const BinaryRecord &r) {
    if (r.stm > 1) return false;
    int wk = 0, bk = 0;
    for (int sq = 0; sq < 64; sq++) {
        uint8_t c = r.board[sq];
        if (c > 12) return false;
        if (c == 6) wk++;
        else if (c == 12) bk++;
    }
    return wk == 1 && bk == 1;
}

static void mkdir_p(const std::string &path) {
    std::string tmp = path;
    for (size_t i = 1; i < tmp.size(); i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            mkdir(tmp.c_str(), 0755);
            tmp[i] = '/';
        }
    }
    mkdir(tmp.c_str(), 0755);
}

static bool file_exists(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

static void check_protection(const std::string &out_path) {
    if (out_path.empty()) {
        std::fprintf(stderr, "FATAL: --out cannot be empty\n");
        std::exit(1);
    }
    if (file_exists(out_path)) {
        std::fprintf(stderr, "FATAL: Output '%s' already exists (NNUE protection)\n", out_path.c_str());
        std::exit(1);
    }
    const char *forbidden[] = {
        "nnue_project/data/", "data_gen/", "data_gen3/", "data_gen4/", "data_gen5/",
        "data_mixed/", "nnue_project/r2/", "exp_r2_gen3", "src/weights", "quantised.bin",
        "nnue.pt", "data_selfplay"
    };
    for (const char *f : forbidden) {
        if (out_path.find(f) != std::string::npos) {
            std::fprintf(stderr, "FATAL: Output path '%s' matches protected pattern '%s'\n", out_path.c_str(), f);
            std::exit(1);
        }
    }
}

struct SourceSpec {
    std::string path;
    uint64_t cap; // 0 = all
};

static std::vector<std::string> expand_source(const std::string &path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        std::fprintf(stderr, "FATAL: Source not found: %s\n", path.c_str());
        std::exit(1);
    }
    std::vector<std::string> files;
    if (S_ISREG(st.st_mode)) {
        files.push_back(path);
        return files;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path.c_str());
        if (!d) {
            std::fprintf(stderr, "FATAL: Cannot open dir: %s\n", path.c_str());
            std::exit(1);
        }
        struct dirent *ent;
        while ((ent = readdir(d)) != nullptr) {
            std::string name = ent->d_name;
            if (name.size() > 4 && name.substr(name.size() - 4) == ".bin") {
                files.push_back(path + "/" + name);
            }
        }
        closedir(d);
        std::sort(files.begin(), files.end());
        if (files.empty()) {
            std::fprintf(stderr, "FATAL: No .bin files in %s\n", path.c_str());
            std::exit(1);
        }
        return files;
    }
    std::fprintf(stderr, "FATAL: Unsupported source type: %s\n", path.c_str());
    std::exit(1);
}

int main(int argc, char **argv) {
    std::vector<SourceSpec> sources;
    std::vector<std::string> excludes;
    std::string out_path;
    uint64_t seed = 42;
    int num_buckets = 256;
    bool skip_mate = false;
    bool validate = true;

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--src" && i + 1 < argc) {
            std::string spec = argv[++i];
            auto pos = spec.rfind(':');
            SourceSpec s{spec, 0};
            if (pos != std::string::npos && pos > 0) {
                std::string tail = spec.substr(pos + 1);
                bool digits = !tail.empty() && std::all_of(tail.begin(), tail.end(), ::isdigit);
                if (digits) {
                    s.path = spec.substr(0, pos);
                    s.cap = std::strtoull(tail.c_str(), nullptr, 10);
                }
            }
            sources.push_back(s);
        } else if (arg == "--exclude" && i + 1 < argc) {
            excludes.push_back(argv[++i]);
        } else if (arg == "--out" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (arg == "--seed" && i + 1 < argc) {
            seed = std::strtoull(argv[++i], nullptr, 10);
        } else if (arg == "--buckets" && i + 1 < argc) {
            num_buckets = std::atoi(argv[++i]);
        } else if (arg == "--skip-mate") {
            skip_mate = true;
        } else if (arg == "--no-validate") {
            validate = false;
        } else {
            std::fprintf(stderr, "Unknown arg: %s\n", arg.c_str());
            return 1;
        }
    }

    if (sources.empty() || out_path.empty()) {
        std::fprintf(stderr, "Usage: %s --src PATH[:CAP] ... [--exclude PATH ...] --out OUT.bin [--seed N] [--buckets N] [--skip-mate]\n", argv[0]);
        return 1;
    }

    check_protection(out_path);

    auto slash = out_path.rfind('/');
    if (slash != std::string::npos) {
        mkdir_p(out_path.substr(0, slash));
    }

    std::unordered_set<uint64_t> excl_hashes;
    for (const auto &ep : excludes) {
        FILE *ef = std::fopen(ep.c_str(), "rb");
        if (!ef) {
            std::fprintf(stderr, "FATAL: Cannot open exclude file %s\n", ep.c_str());
            return 1;
        }
        BinaryRecord buf[4096];
        size_t cnt = 0;
        while (true) {
            size_t got = std::fread(buf, sizeof(BinaryRecord), 4096, ef);
            if (!got) break;
            for (size_t j = 0; j < got; j++) {
                excl_hashes.insert(hash_board_stm(buf[j]));
                cnt++;
            }
        }
        std::fclose(ef);
        std::printf("Loaded %zu exclude records from %s (unique keys: %zu)\n", cnt, ep.c_str(), excl_hashes.size());
    }

    std::string tmp_dir = out_path + ".tmp_buckets";
    mkdir_p(tmp_dir);
    std::vector<FILE *> bfiles(num_buckets, nullptr);
    std::vector<std::string> bpaths(num_buckets);
    std::vector<std::vector<BinaryRecord>> bbufs(num_buckets);
    const size_t BBUF_CAP = 4096;
    for (int b = 0; b < num_buckets; b++) {
        bpaths[b] = tmp_dir + "/b_" + std::to_string(b) + ".bin";
        bfiles[b] = std::fopen(bpaths[b].c_str(), "wb");
        if (!bfiles[b]) {
            std::fprintf(stderr, "FATAL: Failed creating temp bucket %s\n", bpaths[b].c_str());
            return 1;
        }
        bbufs[b].reserve(BBUF_CAP);
    }

    std::mt19937_64 rng(seed);
    uint64_t total_kept = 0, total_excl = 0, total_mate = 0, total_bad = 0;

    const size_t CHUNK = 65536;
    std::vector<BinaryRecord> rbuf(CHUNK);

    for (const auto &src : sources) {
        auto files = expand_source(src.path);
        uint64_t src_avail = 0;
        std::vector<uint64_t> file_recs(files.size());
        for (size_t fi = 0; fi < files.size(); fi++) {
            struct stat st;
            stat(files[fi].c_str(), &st);
            if (st.st_size % sizeof(BinaryRecord) != 0) {
                std::fprintf(stderr, "FATAL: File %s size not divisible by 68\n", files[fi].c_str());
                return 1;
            }
            file_recs[fi] = static_cast<uint64_t>(st.st_size) / sizeof(BinaryRecord);
            src_avail += file_recs[fi];
        }

        uint64_t kept_src = 0;
        double accept_prob = (src.cap > 0 && src.cap < src_avail)
                             ? static_cast<double>(src.cap) / static_cast<double>(src_avail)
                             : 1.0;

        for (size_t fi = 0; fi < files.size(); fi++) {
            FILE *fp = std::fopen(files[fi].c_str(), "rb");
            if (!fp) {
                std::fprintf(stderr, "FATAL: Cannot open %s\n", files[fi].c_str());
                return 1;
            }
            uint64_t rem_file = file_recs[fi];
            while (rem_file > 0) {
                size_t want = static_cast<size_t>(std::min<uint64_t>(rem_file, CHUNK));
                size_t got = std::fread(rbuf.data(), sizeof(BinaryRecord), want, fp);
                if (got == 0) break;
                rem_file -= got;

                for (size_t j = 0; j < got; j++) {
                    if (src.cap > 0 && src.cap < src_avail) {
                        // Uniform probabilistic sampling using dynamic remaining fraction
                        // fallback to fixed prob + cap guard; since input files are sequential games,
                        // reading file-order with random probability keeps I/O sequential and fast.
                        if (static_cast<double>(rng() >> 11) * (1.0 / 9007199254740992.0) >= accept_prob) {
                            continue;
                        }
                    }
                    const BinaryRecord &r = rbuf[j];
                    if (validate && !is_valid_record(r)) { total_bad++; continue; }
                    if (skip_mate && (r.flags & 1)) { total_mate++; continue; }
                    if (!excl_hashes.empty() && excl_hashes.count(hash_board_stm(r))) { total_excl++; continue; }

                    int b = static_cast<int>(rng() % static_cast<uint64_t>(num_buckets));
                    bbufs[b].push_back(r);
                    if (bbufs[b].size() == BBUF_CAP) {
                        std::fwrite(bbufs[b].data(), sizeof(BinaryRecord), BBUF_CAP, bfiles[b]);
                        bbufs[b].clear();
                    }
                    kept_src++;
                    total_kept++;
                }
            }
            std::fclose(fp);
        }
        std::printf("Source %-45s | avail=%llu | kept=%llu\n",
                    src.path.c_str(), (unsigned long long)src_avail, (unsigned long long)kept_src);
        std::fflush(stdout);
    }

    for (int b = 0; b < num_buckets; b++) {
        if (!bbufs[b].empty()) {
            std::fwrite(bbufs[b].data(), sizeof(BinaryRecord), bbufs[b].size(), bfiles[b]);
            bbufs[b].clear();
        }
        std::fclose(bfiles[b]);
    }

    // Pass 2: Shuffle each bucket in RAM and append to final output
    int out_fd = open(out_path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (out_fd < 0) {
        std::fprintf(stderr, "FATAL: Cannot create %s: %s\n", out_path.c_str(), std::strerror(errno));
        return 1;
    }
    FILE *out_fp = fdopen(out_fd, "wb");
    uint64_t total_written = 0;
    std::vector<BinaryRecord> bucket_vec;
    for (int b = 0; b < num_buckets; b++) {
        struct stat st;
        stat(bpaths[b].c_str(), &st);
        size_t n = static_cast<size_t>(st.st_size) / sizeof(BinaryRecord);
        bucket_vec.resize(n);
        if (n > 0) {
            FILE *bf = std::fopen(bpaths[b].c_str(), "rb");
            size_t got = std::fread(bucket_vec.data(), sizeof(BinaryRecord), n, bf);
            std::fclose(bf);
            bucket_vec.resize(got);
            std::shuffle(bucket_vec.begin(), bucket_vec.end(), rng);
            size_t wr = std::fwrite(bucket_vec.data(), sizeof(BinaryRecord), got, out_fp);
            if (wr != got) {
                std::fprintf(stderr, "FATAL: Write error to %s\n", out_path.c_str());
                return 1;
            }
            total_written += wr;
        }
        std::remove(bpaths[b].c_str());
    }
    std::fclose(out_fp);
    rmdir(tmp_dir.c_str());

    std::printf("Done: wrote %llu records (%.2f GB) to %s | excluded=%llu mate_skipped=%llu invalid=%llu\n",
                (unsigned long long)total_written,
                static_cast<double>(total_written * 68ULL) / (1024.0 * 1024.0 * 1024.0),
                out_path.c_str(),
                (unsigned long long)total_excl,
                (unsigned long long)total_mate,
                (unsigned long long)total_bad);
    return 0;
}
