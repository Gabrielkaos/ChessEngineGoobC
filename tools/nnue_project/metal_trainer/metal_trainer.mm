// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

#include "threats.h"

static uint32_t MAX_FEATS = 32;   // pieces plus threat features, set once at startup
static constexpr uint32_t STRIPE_COUNT = 32;
static constexpr uint32_t NUM_OUTPUT_BUCKETS = 8;
static constexpr uint32_t NUM_FEATURES = 768;
static constexpr float QA = 255.0f;
static constexpr float QB = 64.0f;
static constexpr float THR_LIMIT = 127.0f / 255.0f;   // threat rows are exported as int8 at scale QA
static constexpr int FAST_OUT_W_LIMIT = 128;

#pragma pack(push, 1)
struct BinaryRecord {
    uint8_t board[64];
    uint8_t stm;
    int16_t eval;
    uint8_t flags;
};

struct GOOBTrailer {
    char magic[8];
    uint32_t version;
    uint32_t flags;
    uint32_t king_buckets;
    uint32_t hidden_size;
    uint32_t output_buckets;
    uint8_t reserved[20];
};
#pragma pack(pop)
static_assert(sizeof(BinaryRecord) == 68, "BinaryRecord must be 68 bytes");
static_assert(sizeof(GOOBTrailer) == 48, "GOOBTrailer must be 48 bytes");

struct TrainParams {
    uint32_t batch_size;
    uint32_t l1_size;
    uint32_t king_buckets;
    uint32_t arch_type;
    uint32_t out_dim;
    uint32_t pos_per_tg;
    float scale_ratio;
    float loss_power;
    float inv_batch;
    float lr;
    float beta1;
    float beta2;
    float eps;
    float bc1;
    float bc2;
    float weight_decay;
    float bucket_decay;
    float clip_limit;
    uint32_t num_features;
    float ft_lr_scale;
    uint32_t thr_base;
    uint32_t thr_width;
};

struct BatchMeta {
    uint8_t feat_count;
    uint8_t bucket;
    uint16_t pieces;
    float target;
};

static const uint8_t KING_BUCKET_4[64] = {
    0, 0, 1, 1, 1, 1, 0, 0,
    2, 2, 2, 2, 2, 2, 2, 2,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3,
};

static const uint8_t KING_BUCKET_8[64] = {
    0, 0, 1, 1, 1, 1, 0, 0,
    2, 2, 3, 3, 3, 3, 2, 2,
    4, 4, 4, 4, 4, 4, 4, 4,
    5, 5, 5, 5, 5, 5, 5, 5,
    6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6,
    7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7,
};

static inline uint8_t get_king_bucket(uint32_t king_buckets, int rel_sq) {
    if (king_buckets <= 1) return 0;
    if (king_buckets == 4) return KING_BUCKET_4[rel_sq];
    if (king_buckets == 8) return KING_BUCKET_8[rel_sq];
    // Generic fallback for K=12 etc.: rank*... (extend when needed)
    return static_cast<uint8_t>(std::min<uint32_t>(king_buckets - 1, KING_BUCKET_8[rel_sq]));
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

static void decode_batch(
    const BinaryRecord *recs,
    uint32_t count,
    uint16_t *us_feats,
    uint16_t *them_feats,
    BatchMeta *meta,
    bool mirror,
    uint32_t king_buckets,
    float cp_scale,
    float base_cp_scale,
    float wdl_lambda,
    bool pure_eval_override = false,
    int threats = 0
) {
    const uint32_t chunk = 1024;
    dispatch_apply((count + chunk - 1) / chunk, DISPATCH_APPLY_AUTO, ^(size_t ci) {
    for (uint32_t p = static_cast<uint32_t>(ci) * chunk; p < std::min<uint32_t>(count, (static_cast<uint32_t>(ci) + 1) * chunk); p++) {
        const BinaryRecord &r = recs[p];
        int wk = 0, bk = 0;
        for (int sq = 0; sq < 64; sq++) {
            uint8_t c = r.board[sq];
            if (c == 6) wk = sq;
            else if (c == 12) bk = sq;
        }
        int flip_w = (mirror && (wk & 7) >= 4) ? 7 : 0;
        int flip_b = (mirror && (bk & 7) >= 4) ? 7 : 0;
        int bkt_w = get_king_bucket(king_buckets, wk);
        int bkt_b = get_king_bucket(king_buckets, bk ^ 56);

        uint16_t *dst_us = us_feats + p * MAX_FEATS;
        uint16_t *dst_th = them_feats + p * MAX_FEATS;
        uint32_t fc = 0;
        int stm = r.stm & 1;

        for (int sq = 0; sq < 64; sq++) {
            uint8_t c = r.board[sq];
            if (c == 0) continue;
            int color = (c - 1) / 6;
            int pt = (c - 1) % 6;
            uint16_t wf = static_cast<uint16_t>(bkt_w * 768 + color * 384 + pt * 64 + (sq ^ flip_w));
            uint16_t bf = static_cast<uint16_t>(bkt_b * 768 + (color ^ 1) * 384 + pt * 64 + ((sq ^ 56) ^ flip_b));
            if (fc < 32) {
                if (stm == 0) {
                    dst_us[fc] = wf;
                    dst_th[fc] = bf;
                } else {
                    dst_us[fc] = bf;
                    dst_th[fc] = wf;
                }
                fc++;
            }
        }

        int out_bkt = (static_cast<int>(fc) - 2) / 4;
        if (out_bkt < 0) out_bkt = 0;
        if (out_bkt > 7) out_bkt = 7;

        float cp_stm = (stm == 0) ? static_cast<float>(r.eval) : -static_cast<float>(r.eval);
        int res_code = (r.flags >> 1) & 0x03;
        float target;
        if (res_code == 0) {
            target = 1.0f / (1.0f + std::exp(-cp_stm / base_cp_scale));
        } else {
            float eval_t = 1.0f / (1.0f + std::exp(-cp_stm / cp_scale));
            if (pure_eval_override) {
                target = eval_t;
            } else {
                float w_res = (res_code == 1) ? 1.0f : (res_code == 2 ? 0.5f : 0.0f);
                float wdl_stm = (stm == 0) ? w_res : (1.0f - w_res);
                target = wdl_lambda * eval_t + (1.0f - wdl_lambda) * wdl_stm;
            }
        }

        meta[p].pieces = static_cast<uint16_t>(fc);
        if (threats) {
            uint16_t tw[160], tb[160];
            int n = threat_features(threats, r.board, flip_w, flip_b, tw, tb, static_cast<int>(MAX_FEATS - 32));
            uint16_t base = static_cast<uint16_t>(king_buckets * 768);
            for (int i = 0; i < n; i++, fc++) {
                dst_us[fc] = static_cast<uint16_t>(base + (stm == 0 ? tw[i] : tb[i]));
                dst_th[fc] = static_cast<uint16_t>(base + (stm == 0 ? tb[i] : tw[i]));
            }
        }
        meta[p].feat_count = static_cast<uint8_t>(fc);
        meta[p].bucket = static_cast<uint8_t>(out_bkt);
        meta[p].target = target;
    }
    });
}

struct Config {
    std::string train_path;
    std::vector<std::string> val_paths;
    std::string out_dir;
    std::string resume_path;
    std::string shader_path = "tools/nnue_project/metal_trainer/nnue_metal.metal";
    uint32_t arch_type = 0; // 0=screlu, 1=pairwise
    uint32_t l1_size = 1024;
    uint32_t king_buckets = 4;
    bool mirror = true;
    int threats = 0;           // see threats.h
    float thr_lr_scale = 1.0f;
    uint32_t thr_width = 0;    // neurons that receive threat rows (0 = all)
    std::string init_path;     // warm start: weights only, fresh optimizer and schedule
    uint32_t batch_size = 16384;
    uint64_t total_samples = 5000000000ULL;
    float lr = 1e-3f;
    float lr_min = 1e-5f;
    float warmup_frac = 0.01f;
    float weight_decay = 0.0f;
    float bucket_decay = 1e-4f;
    float ft_lr_scale = -1.0f; // auto: 0.5 when K > 1, 1.0 when K == 1
    float clip_limit = 1.98f;
    float cp_scale = 155.0f;
    float base_cp_scale = 177.0f;
    float engine_scale = 400.0f;
    float wdl_lambda = 0.75f;
    float loss_power = 2.6f;
    uint32_t pos_per_tg = 1;
    uint64_t seed = 42;
    uint64_t val_every = 5000;
    uint64_t save_every = 20000;
    uint64_t log_every = 500;
    uint64_t val_limit = 200000;
    bool self_test = false;
    uint64_t bench_samples = 0;
};

struct MetalTrainer {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> pso_fold = nil;
    id<MTLComputePipelineState> pso_fwd_val = nil;
    id<MTLComputePipelineState> pso_fwd_bwd = nil;
    id<MTLComputePipelineState> pso_adam_ft = nil;
    id<MTLComputePipelineState> pso_adam_dense = nil;
    id<MTLComputePipelineState> pso_adam_thr = nil;
    int threats = 0;
    uint32_t thr_w = 0;        // neurons that receive threat rows
    size_t n_thr = 0;          // threat floats after the piece rows in ft_eff
    float thr_lr_scale = 1.0f;
    id<MTLBuffer> buf_thr_m = nil, buf_thr_v = nil;

    uint32_t l1 = 1024;
    uint32_t K = 4;
    uint32_t arch = 0;
    uint32_t out_dim = 2048;
    uint32_t batch_size = 16384;

    // Parameter buffers (Shared unified memory)
    id<MTLBuffer> buf_ft_shared = nil, buf_ft_shared_m = nil, buf_ft_shared_v = nil;
    id<MTLBuffer> buf_ft_buckets = nil, buf_ft_buckets_m = nil, buf_ft_buckets_v = nil;
    id<MTLBuffer> buf_ft_eff = nil, buf_ft_eff_grad = nil;
    id<MTLBuffer> buf_ft_bias = nil, buf_ft_bias_m = nil, buf_ft_bias_v = nil, buf_ft_bias_grad = nil;
    id<MTLBuffer> buf_out_w = nil, buf_out_w_m = nil, buf_out_w_v = nil, buf_out_w_grad = nil;
    id<MTLBuffer> buf_out_b = nil, buf_out_b_m = nil, buf_out_b_v = nil, buf_out_b_grad = nil;
    id<MTLBuffer> buf_loss_accum = nil;

    // Double-buffered batch inputs + dedicated validation buffers
    id<MTLBuffer> buf_us[2] = {nil, nil};
    id<MTLBuffer> buf_them[2] = {nil, nil};
    id<MTLBuffer> buf_meta[2] = {nil, nil};
    id<MTLBuffer> buf_val_us = nil, buf_val_them = nil, buf_val_meta = nil;
    id<MTLBuffer> buf_val_preds = nil;

    bool init(const Config &cfg) {
        l1 = cfg.l1_size;
        K = cfg.king_buckets;
        arch = cfg.arch_type;
        out_dim = (arch == 0) ? (2 * l1) : l1;
        batch_size = cfg.batch_size;
        threats = cfg.threats;
        thr_lr_scale = cfg.thr_lr_scale;
        thr_w = cfg.thr_width ? cfg.thr_width : l1;
        n_thr = static_cast<size_t>(threat_dims(threats)) * thr_w;
        MAX_FEATS = 32 + threat_max_active(threats);

        device = MTLCreateSystemDefaultDevice();
        if (!device) {
            std::fprintf(stderr, "FATAL: No Metal device found\n");
            return false;
        }
        queue = [device newCommandQueue];

        NSError *err = nil;
        NSString *srcPath = [NSString stringWithUTF8String:cfg.shader_path.c_str()];
        NSString *src = [NSString stringWithContentsOfFile:srcPath encoding:NSUTF8StringEncoding error:&err];
        if (!src) {
            std::fprintf(stderr, "FATAL: Cannot read shader %s: %s\n",
                         cfg.shader_path.c_str(), [[err localizedDescription] UTF8String]);
            return false;
        }

        src = [[NSString stringWithFormat:@"#define MAX_FEATS_N %u\n", MAX_FEATS] stringByAppendingString:src];
        MTLCompileOptions *opts = [[MTLCompileOptions alloc] init];
        if (@available(macOS 13.0, *)) {
            opts.languageVersion = MTLLanguageVersion3_0;
        }
        id<MTLLibrary> lib = [device newLibraryWithSource:src options:opts error:&err];
        if (!lib) {
            std::fprintf(stderr, "FATAL: Metal shader compile failed:\n%s\n",
                         [[err localizedDescription] UTF8String]);
            return false;
        }

        auto make_pso = [&](const char *name) -> id<MTLComputePipelineState> {
            id<MTLFunction> fn = [lib newFunctionWithName:[NSString stringWithUTF8String:name]];
            if (!fn) {
                std::fprintf(stderr, "FATAL: Missing kernel %s\n", name);
                return nil;
            }
            NSError *perr = nil;
            id<MTLComputePipelineState> pso = [device newComputePipelineStateWithFunction:fn error:&perr];
            if (!pso) {
                std::fprintf(stderr, "FATAL: Pipeline %s failed: %s\n", name, [[perr localizedDescription] UTF8String]);
                return nil;
            }
            return pso;
        };

        pso_fold = make_pso("fold_ft");
        pso_fwd_val = make_pso("forward_val_kernel");
        pso_fwd_bwd = make_pso("fwd_bwd_kernel");
        pso_adam_ft = make_pso("adamw_ft_step");
        pso_adam_dense = make_pso("adamw_dense_step");
        pso_adam_thr = make_pso("adamw_thr_step");
        if (!pso_adam_thr || !pso_fold || !pso_fwd_val || !pso_fwd_bwd || !pso_adam_ft || !pso_adam_dense) return false;

        auto alloc_f = [&](size_t count) -> id<MTLBuffer> {
            id<MTLBuffer> b = [device newBufferWithLength:count * sizeof(float) options:MTLResourceStorageModeShared];
            std::memset([b contents], 0, count * sizeof(float));
            return b;
        };

        size_t n_shared = static_cast<size_t>(NUM_FEATURES) * l1;
        size_t n_bkt = static_cast<size_t>(K) * n_shared;
        size_t n_ow = static_cast<size_t>(NUM_OUTPUT_BUCKETS) * out_dim;

        buf_ft_shared = alloc_f(n_shared);
        buf_ft_shared_m = alloc_f(n_shared);
        buf_ft_shared_v = alloc_f(n_shared);

        buf_ft_buckets = alloc_f(n_bkt);
        buf_ft_buckets_m = alloc_f(n_bkt);
        buf_ft_buckets_v = alloc_f(n_bkt);

        buf_ft_eff = alloc_f(n_bkt + n_thr);
        buf_ft_eff_grad = alloc_f(n_bkt + n_thr);
        if (n_thr) {
            buf_thr_m = alloc_f(n_thr);
            buf_thr_v = alloc_f(n_thr);
        }

        buf_ft_bias = alloc_f(l1);
        buf_ft_bias_m = alloc_f(l1);
        buf_ft_bias_v = alloc_f(l1);
        buf_ft_bias_grad = alloc_f(static_cast<size_t>(STRIPE_COUNT) * l1);

        buf_out_w = alloc_f(n_ow);
        buf_out_w_m = alloc_f(n_ow);
        buf_out_w_v = alloc_f(n_ow);
        buf_out_w_grad = alloc_f(static_cast<size_t>(STRIPE_COUNT) * n_ow);

        buf_out_b = alloc_f(NUM_OUTPUT_BUCKETS);
        buf_out_b_m = alloc_f(NUM_OUTPUT_BUCKETS);
        buf_out_b_v = alloc_f(NUM_OUTPUT_BUCKETS);
        buf_out_b_grad = alloc_f(static_cast<size_t>(STRIPE_COUNT) * NUM_OUTPUT_BUCKETS);

        buf_loss_accum = alloc_f(STRIPE_COUNT);

        for (int s = 0; s < 2; s++) {
            buf_us[s] = [device newBufferWithLength:static_cast<size_t>(batch_size) * MAX_FEATS * sizeof(uint16_t)
                                            options:MTLResourceStorageModeShared];
            buf_them[s] = [device newBufferWithLength:static_cast<size_t>(batch_size) * MAX_FEATS * sizeof(uint16_t)
                                              options:MTLResourceStorageModeShared];
            buf_meta[s] = [device newBufferWithLength:static_cast<size_t>(batch_size) * sizeof(BatchMeta)
                                              options:MTLResourceStorageModeShared];
        }
        buf_val_us = [device newBufferWithLength:static_cast<size_t>(batch_size) * MAX_FEATS * sizeof(uint16_t)
                                         options:MTLResourceStorageModeShared];
        buf_val_them = [device newBufferWithLength:static_cast<size_t>(batch_size) * MAX_FEATS * sizeof(uint16_t)
                                           options:MTLResourceStorageModeShared];
        buf_val_meta = [device newBufferWithLength:static_cast<size_t>(batch_size) * sizeof(BatchMeta)
                                           options:MTLResourceStorageModeShared];
        buf_val_preds = alloc_f(batch_size);
        return true;
    }

    void init_weights(uint64_t seed) {
        std::mt19937_64 rng(seed);
        float ft_bound = std::sqrt(3.0f / static_cast<float>(l1));
        float ow_bound = std::sqrt(3.0f / static_cast<float>(out_dim));
        std::uniform_real_distribution<float> dist_ft(-ft_bound, ft_bound);
        std::uniform_real_distribution<float> dist_ow(-ow_bound, ow_bound);

        float *ft_s = static_cast<float *>([buf_ft_shared contents]);
        for (size_t i = 0; i < static_cast<size_t>(NUM_FEATURES) * l1; i++) ft_s[i] = dist_ft(rng);

        float *ow = static_cast<float *>([buf_out_w contents]);
        for (size_t i = 0; i < static_cast<size_t>(NUM_OUTPUT_BUCKETS) * out_dim; i++) ow[i] = dist_ow(rng);

        std::memset([buf_ft_buckets contents], 0, [buf_ft_buckets length]);
        std::memset([buf_ft_bias contents], 0, [buf_ft_bias length]);
        std::memset([buf_out_b contents], 0, [buf_out_b length]);
        fold_sync();
    }

    void fold_sync() {
        TrainParams tp{};
        tp.l1_size = l1;
        tp.king_buckets = K;
        tp.num_features = NUM_FEATURES;
        tp.thr_base = K * NUM_FEATURES;
        tp.thr_width = thr_w;
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:pso_fold];
        [enc setBuffer:buf_ft_shared offset:0 atIndex:0];
        [enc setBuffer:buf_ft_buckets offset:0 atIndex:1];
        [enc setBuffer:buf_ft_eff offset:0 atIndex:2];
        [enc setBytes:&tp length:sizeof(tp) atIndex:3];
        uint32_t total = K * NUM_FEATURES * l1;
        [enc dispatchThreads:MTLSizeMake(total, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }

    id<MTLCommandBuffer> encode_step(int slot, const TrainParams &tp) {
        id<MTLCommandBuffer> cb = [queue commandBuffer];

        // 1. Forward + Backward
        {
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso_fwd_bwd];
            [enc setBuffer:buf_ft_eff offset:0 atIndex:0];
            [enc setBuffer:buf_ft_bias offset:0 atIndex:1];
            [enc setBuffer:buf_out_w offset:0 atIndex:2];
            [enc setBuffer:buf_out_b offset:0 atIndex:3];
            [enc setBuffer:buf_us[slot] offset:0 atIndex:4];
            [enc setBuffer:buf_them[slot] offset:0 atIndex:5];
            [enc setBuffer:buf_meta[slot] offset:0 atIndex:6];
            [enc setBuffer:buf_ft_eff_grad offset:0 atIndex:7];
            [enc setBuffer:buf_ft_bias_grad offset:0 atIndex:8];
            [enc setBuffer:buf_out_w_grad offset:0 atIndex:9];
            [enc setBuffer:buf_out_b_grad offset:0 atIndex:10];
            [enc setBuffer:buf_loss_accum offset:0 atIndex:11];
            [enc setBytes:&tp length:sizeof(tp) atIndex:12];

            uint32_t num_tgs = (tp.batch_size + tp.pos_per_tg - 1) / tp.pos_per_tg;
            [enc dispatchThreadgroups:MTLSizeMake(num_tgs, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
            [enc endEncoding];
        }

        // 2. AdamW FT step (updates ft_shared & ft_buckets, clips, folds ft_eff, zeroes ft_eff_grad)
        {
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso_adam_ft];
            [enc setBuffer:buf_ft_shared offset:0 atIndex:0];
            [enc setBuffer:buf_ft_shared_m offset:0 atIndex:1];
            [enc setBuffer:buf_ft_shared_v offset:0 atIndex:2];
            [enc setBuffer:buf_ft_buckets offset:0 atIndex:3];
            [enc setBuffer:buf_ft_buckets_m offset:0 atIndex:4];
            [enc setBuffer:buf_ft_buckets_v offset:0 atIndex:5];
            [enc setBuffer:buf_ft_eff offset:0 atIndex:6];
            [enc setBuffer:buf_ft_eff_grad offset:0 atIndex:7];
            [enc setBytes:&tp length:sizeof(tp) atIndex:8];
            uint32_t per_bkt = NUM_FEATURES * l1;
            [enc dispatchThreads:MTLSizeMake(per_bkt, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
            [enc endEncoding];
        }

        // 2b. AdamW on the threat rows
        if (n_thr) {
            size_t off = static_cast<size_t>(K) * NUM_FEATURES * l1 * sizeof(float);
            TrainParams tt = tp;
            tt.lr = tp.lr * thr_lr_scale;
            float limit = THR_LIMIT;
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso_adam_thr];
            [enc setBuffer:buf_ft_eff offset:off atIndex:0];
            [enc setBuffer:buf_thr_m offset:0 atIndex:1];
            [enc setBuffer:buf_thr_v offset:0 atIndex:2];
            [enc setBuffer:buf_ft_eff_grad offset:off atIndex:3];
            [enc setBytes:&tt length:sizeof(tt) atIndex:4];
            [enc setBytes:&limit length:sizeof(limit) atIndex:5];
            [enc dispatchThreads:MTLSizeMake(n_thr, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
            [enc endEncoding];
        }

        // 3. AdamW dense step (ft_bias, out_w, out_b, stripe reduction & zeroing)
        {
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso_adam_dense];
            [enc setBuffer:buf_ft_bias offset:0 atIndex:0];
            [enc setBuffer:buf_ft_bias_m offset:0 atIndex:1];
            [enc setBuffer:buf_ft_bias_v offset:0 atIndex:2];
            [enc setBuffer:buf_ft_bias_grad offset:0 atIndex:3];
            [enc setBuffer:buf_out_w offset:0 atIndex:4];
            [enc setBuffer:buf_out_w_m offset:0 atIndex:5];
            [enc setBuffer:buf_out_w_v offset:0 atIndex:6];
            [enc setBuffer:buf_out_w_grad offset:0 atIndex:7];
            [enc setBuffer:buf_out_b offset:0 atIndex:8];
            [enc setBuffer:buf_out_b_m offset:0 atIndex:9];
            [enc setBuffer:buf_out_b_v offset:0 atIndex:10];
            [enc setBuffer:buf_out_b_grad offset:0 atIndex:11];
            [enc setBytes:&tp length:sizeof(tp) atIndex:12];
            uint32_t total = l1 + NUM_OUTPUT_BUCKETS * out_dim + NUM_OUTPUT_BUCKETS;
            [enc dispatchThreads:MTLSizeMake(total, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
            [enc endEncoding];
        }

        [cb commit];
        return cb;
    }

    // Forward-only on slot 0 (up to batch_size positions)
    void forward_val_sync(uint32_t n, float scale_ratio, float *out_preds) {
        TrainParams tp{};
        tp.batch_size = n;
        tp.l1_size = l1;
        tp.king_buckets = K;
        tp.arch_type = arch;
        tp.out_dim = out_dim;
        tp.scale_ratio = scale_ratio;
        tp.num_features = NUM_FEATURES;
        tp.thr_base = K * NUM_FEATURES;
        tp.thr_width = thr_w;

        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:pso_fwd_val];
        [enc setBuffer:buf_ft_eff offset:0 atIndex:0];
        [enc setBuffer:buf_ft_bias offset:0 atIndex:1];
        [enc setBuffer:buf_out_w offset:0 atIndex:2];
        [enc setBuffer:buf_out_b offset:0 atIndex:3];
        [enc setBuffer:buf_val_us offset:0 atIndex:4];
        [enc setBuffer:buf_val_them offset:0 atIndex:5];
        [enc setBuffer:buf_val_meta offset:0 atIndex:6];
        [enc setBuffer:buf_val_preds offset:0 atIndex:7];
        [enc setBytes:&tp length:sizeof(tp) atIndex:8];
        [enc dispatchThreadgroups:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        std::memcpy(out_preds, [buf_val_preds contents], n * sizeof(float));
    }

    void save_checkpoint(const std::string &path, uint64_t step, uint64_t seed) {
        std::string tmp = path + ".tmp";
        FILE *f = std::fopen(tmp.c_str(), "wb");
        if (!f) {
            std::fprintf(stderr, "Warning: failed to save checkpoint %s\n", path.c_str());
            return;
        }
        uint32_t magic = threats ? 0x474D5432 : 0x474D5431; // "GMT2" (threat rows appended) or "GMT1"
        fwrite(&magic, 4, 1, f);
        fwrite(&arch, 4, 1, f);
        fwrite(&l1, 4, 1, f);
        fwrite(&K, 4, 1, f);
        fwrite(&step, 8, 1, f);
        fwrite(&seed, 8, 1, f);

        auto write_buf = [&](id<MTLBuffer> b) {
            fwrite([b contents], 1, [b length], f);
        };
        write_buf(buf_ft_shared); write_buf(buf_ft_shared_m); write_buf(buf_ft_shared_v);
        write_buf(buf_ft_buckets); write_buf(buf_ft_buckets_m); write_buf(buf_ft_buckets_v);
        write_buf(buf_ft_bias); write_buf(buf_ft_bias_m); write_buf(buf_ft_bias_v);
        write_buf(buf_out_w); write_buf(buf_out_w_m); write_buf(buf_out_w_v);
        write_buf(buf_out_b); write_buf(buf_out_b_m); write_buf(buf_out_b_v);
        if (threats) {
            uint32_t set = static_cast<uint32_t>(threats) | thr_w << 8;
            fwrite(&set, 4, 1, f);
            fwrite(static_cast<const float *>([buf_ft_eff contents]) + static_cast<size_t>(K) * NUM_FEATURES * l1, sizeof(float), n_thr, f);
            write_buf(buf_thr_m); write_buf(buf_thr_v);
        }
        fclose(f);
        std::rename(tmp.c_str(), path.c_str());
    }

    // weights_only: warm start. Optimizer state stays zero, and a checkpoint without threat
    // rows is accepted (they start at zero, so the net starts out identical).
    bool load_checkpoint(const std::string &path, uint64_t &out_step, uint64_t &out_seed, bool weights_only = false) {
        FILE *f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        uint32_t magic, c_arch, c_l1, c_K;
        if (fread(&magic, 4, 1, f) != 1 || (magic != 0x474D5431 && magic != 0x474D5432)) { fclose(f); return false; }
        bool has_thr = magic == 0x474D5432;
        if ((threats != 0) != has_thr && !(weights_only && !has_thr)) { fclose(f); return false; }
        fread(&c_arch, 4, 1, f);
        fread(&c_l1, 4, 1, f);
        fread(&c_K, 4, 1, f);
        if (c_arch != arch || c_l1 != l1 || c_K != K) {
            std::fprintf(stderr, "FATAL: checkpoint arch mismatch\n");
            fclose(f);
            return false;
        }
        fread(&out_step, 8, 1, f);
        fread(&out_seed, 8, 1, f);
        auto read_buf = [&](id<MTLBuffer> b) {
            fread([b contents], 1, [b length], f);
        };
        read_buf(buf_ft_shared); read_buf(buf_ft_shared_m); read_buf(buf_ft_shared_v);
        read_buf(buf_ft_buckets); read_buf(buf_ft_buckets_m); read_buf(buf_ft_buckets_v);
        read_buf(buf_ft_bias); read_buf(buf_ft_bias_m); read_buf(buf_ft_bias_v);
        read_buf(buf_out_w); read_buf(buf_out_w_m); read_buf(buf_out_w_v);
        read_buf(buf_out_b); read_buf(buf_out_b_m); read_buf(buf_out_b_v);
        if (has_thr) {
            uint32_t set = 0;
            fread(&set, 4, 1, f);
            if (set != (static_cast<uint32_t>(threats) | thr_w << 8)) { std::fprintf(stderr, "FATAL: checkpoint threat set mismatch\n"); fclose(f); return false; }
            fread(static_cast<float *>([buf_ft_eff contents]) + static_cast<size_t>(K) * NUM_FEATURES * l1, sizeof(float), n_thr, f);
            read_buf(buf_thr_m); read_buf(buf_thr_v);
        }
        fclose(f);
        if (weights_only) {
            for (id<MTLBuffer> b : {buf_ft_shared_m, buf_ft_shared_v, buf_ft_buckets_m, buf_ft_buckets_v, buf_ft_bias_m, buf_ft_bias_v,
                                    buf_out_w_m, buf_out_w_v, buf_out_b_m, buf_out_b_v}) std::memset([b contents], 0, [b length]);
            if (threats) { std::memset([buf_thr_m contents], 0, [buf_thr_m length]); std::memset([buf_thr_v contents], 0, [buf_thr_v length]); }
        }
        fold_sync();
        return true;
    }

    void export_quantised(const std::string &out_path, bool mirror) {
        fold_sync();
        const float *ft_eff = static_cast<const float *>([buf_ft_eff contents]);
        const float *ft_bias = static_cast<const float *>([buf_ft_bias contents]);
        const float *out_w = static_cast<const float *>([buf_out_w contents]);
        const float *out_b = static_cast<const float *>([buf_out_b contents]);

        size_t n_ft = static_cast<size_t>(K) * NUM_FEATURES * l1;
        size_t n_ow = static_cast<size_t>(NUM_OUTPUT_BUCKETS) * out_dim;

        std::vector<int16_t> q_ft_w(n_ft), q_ft_b(l1), q_out_w(n_ow), q_out_b(NUM_OUTPUT_BUCKETS);

        auto quant = [](float v, float s, int &clamped) -> int16_t {
            double r = std::round(static_cast<double>(v) * static_cast<double>(s));
            if (r > 32767.0) { clamped++; return 32767; }
            if (r < -32768.0) { clamped++; return -32768; }
            return static_cast<int16_t>(r);
        };

        int cl = 0;
        for (size_t i = 0; i < n_ft; i++) q_ft_w[i] = quant(ft_eff[i], QA, cl);
        for (size_t i = 0; i < l1; i++) q_ft_b[i] = quant(ft_bias[i], QA, cl);
        int max_ow = 0;
        for (size_t i = 0; i < n_ow; i++) {
            q_out_w[i] = quant(out_w[i], QB, cl);
            max_ow = std::max(max_ow, std::abs(static_cast<int>(q_out_w[i])));
        }
        for (size_t i = 0; i < NUM_OUTPUT_BUCKETS; i++) q_out_b[i] = quant(out_b[i], QA * QB, cl);

        // Conservative int16 accumulator bound check (max 32 pieces)
        int64_t max_hi = 0, min_lo = 0;
        for (uint32_t j = 0; j < l1; j++) {
            std::vector<int16_t> col;
            col.reserve(K * NUM_FEATURES);
            for (uint32_t f = 0; f < K * NUM_FEATURES; f++) {
                col.push_back(q_ft_w[f * l1 + j]);
            }
            std::sort(col.begin(), col.end());
            int64_t lo = q_ft_b[j], hi = q_ft_b[j];
            for (int t = 0; t < 32; t++) {
                if (col[t] < 0) lo += col[t];
                int16_t top = col[col.size() - 1 - t];
                if (top > 0) hi += top;
            }
            if (hi > max_hi) max_hi = hi;
            if (lo < min_lo) min_lo = lo;
        }

        std::vector<int8_t> q_thr(n_thr);
        int thr_max = 0;
        for (size_t i = 0; i < n_thr; i++) {
            float v = std::round(ft_eff[n_ft + i] * QA);
            q_thr[i] = static_cast<int8_t>(std::max(-127.0f, std::min(127.0f, v)));
            thr_max = std::max(thr_max, std::abs(static_cast<int>(q_thr[i])));
        }

        GOOBTrailer tr{};
        std::memcpy(tr.magic, "GOOBNNUE", 8);
        tr.version = (arch == 0) ? 2 : 3;
        tr.flags = (mirror ? 1u : 0u) | ((arch == 1) ? 2u : 0u);
        tr.king_buckets = K;
        tr.hidden_size = l1;
        tr.output_buckets = NUM_OUTPUT_BUCKETS;
        if (threats) {
            tr.version = 5;
            tr.flags |= 8u;
            tr.reserved[0] = static_cast<uint8_t>(threats);
            tr.reserved[1] = static_cast<uint8_t>(thr_w / 64);
        }

        FILE *f = std::fopen(out_path.c_str(), "wb");
        if (!f) {
            std::fprintf(stderr, "FATAL: Cannot write %s\n", out_path.c_str());
            return;
        }
        fwrite(q_ft_w.data(), sizeof(int16_t), n_ft, f);
        fwrite(q_ft_b.data(), sizeof(int16_t), l1, f);
        fwrite(q_thr.data(), 1, n_thr, f);
        fwrite(q_out_w.data(), sizeof(int16_t), n_ow, f);
        fwrite(q_out_b.data(), sizeof(int16_t), NUM_OUTPUT_BUCKETS, f);
        fwrite(&tr, sizeof(GOOBTrailer), 1, f);
        fclose(f);

        if (threats) std::printf("Threat set %d: %zu features x %u neurons, max|q|=%d (int8)\n", threats, n_thr / thr_w, thr_w, thr_max);
        std::printf("Exported %s | arch=%s L1=%u K=%u | clamped=%d | max|q_out_w|=%d (limit %d) | acc_bound=[%lld, %lld]\n",
                    out_path.c_str(), arch == 0 ? "SCReLU" : "PairwiseCReLU", l1, K, cl,
                    max_ow, FAST_OUT_W_LIMIT, (long long)min_lo, (long long)max_hi);
    }
};

// Pure CPU float32 reference for exact forward + backward verification
static float cpu_fwd_bwd_ref(
    uint32_t N, uint32_t l1, uint32_t K, uint32_t arch, float scale_ratio, float loss_power,
    const float *ft_eff, const float *ft_bias, const float *out_w, const float *out_b,
    const uint16_t *us_feats, const uint16_t *them_feats, const BatchMeta *meta,
    std::vector<float> &g_ft_eff, std::vector<float> &g_ft_bias,
    std::vector<float> &g_out_w, std::vector<float> &g_out_b,
    std::vector<float> &out_preds, size_t n_extra = 0, uint32_t W = 0
) {
    uint32_t out_dim = (arch == 0) ? (2 * l1) : l1;
    uint32_t H = l1 / 2;
    g_ft_eff.assign(static_cast<size_t>(K) * NUM_FEATURES * l1 + n_extra, 0.0f);
    const size_t kb = static_cast<size_t>(K) * NUM_FEATURES;
    auto row = [&](uint32_t f, uint32_t &w) -> size_t { w = f < kb ? l1 : W; return f < kb ? f * static_cast<size_t>(l1) : kb * l1 + (f - kb) * W; };
    g_ft_bias.assign(l1, 0.0f);
    g_out_w.assign(NUM_OUTPUT_BUCKETS * out_dim, 0.0f);
    g_out_b.assign(NUM_OUTPUT_BUCKETS, 0.0f);
    out_preds.resize(N);

    double total_loss = 0.0;
    std::vector<float> u(l1), t(l1), du(l1), dt(l1);

    for (uint32_t p = 0; p < N; p++) {
        uint32_t cnt = meta[p].feat_count;
        uint32_t bkt = meta[p].bucket;
        float target = meta[p].target;
        for (uint32_t i = 0; i < l1; i++) {
            u[i] = ft_bias[i];
            t[i] = ft_bias[i];
        }
        for (uint32_t j = 0; j < cnt; j++) {
            uint32_t uf = us_feats[p * MAX_FEATS + j];
            uint32_t tf = them_feats[p * MAX_FEATS + j];
            uint32_t w;
            size_t ur = row(uf, w), tr = row(tf, w);
            for (uint32_t i = 0; i < w; i++) {
                u[i] += ft_eff[ur + i];
                t[i] += ft_eff[tr + i];
            }
        }

        float logit = out_b[bkt];
        uint32_t b_off = bkt * out_dim;
        if (arch == 0) {
            for (uint32_t i = 0; i < l1; i++) {
                float cu = std::min(1.0f, std::max(0.0f, u[i]));
                float ct = std::min(1.0f, std::max(0.0f, t[i]));
                logit += (cu * cu) * out_w[b_off + i] + (ct * ct) * out_w[b_off + l1 + i];
            }
        } else {
            for (uint32_t i = 0; i < H; i++) {
                float cul = std::min(1.0f, std::max(0.0f, u[i]));
                float cuh = std::min(1.0f, std::max(0.0f, u[H + i]));
                float ctl = std::min(1.0f, std::max(0.0f, t[i]));
                float cth = std::min(1.0f, std::max(0.0f, t[H + i]));
                logit += (cul * cuh) * out_w[b_off + i] + (ctl * cth) * out_w[b_off + H + i];
            }
        }

        float pred = 1.0f / (1.0f + std::exp(-logit * scale_ratio));
        out_preds[p] = pred;
        float diff = pred - target;
        float adiff = std::fabs(diff);
        float loss = (loss_power == 2.0f) ? (diff * diff) : std::pow(adiff, loss_power);
        total_loss += loss / static_cast<double>(N);

        float dloss_dpred = (loss_power == 2.0f)
                            ? (2.0f * diff)
                            : (loss_power * std::pow(adiff + 1e-12f, loss_power - 1.0f) * (diff >= 0.0f ? 1.0f : -1.0f));
        float d_out = dloss_dpred * pred * (1.0f - pred) * scale_ratio / static_cast<float>(N);

        g_out_b[bkt] += d_out;
        if (arch == 0) {
            for (uint32_t i = 0; i < l1; i++) {
                float cu = std::min(1.0f, std::max(0.0f, u[i]));
                float ct = std::min(1.0f, std::max(0.0f, t[i]));
                g_out_w[b_off + i] += d_out * cu * cu;
                g_out_w[b_off + l1 + i] += d_out * ct * ct;
                du[i] = (u[i] > 0.0f && u[i] < 1.0f) ? (d_out * out_w[b_off + i] * 2.0f * u[i]) : 0.0f;
                dt[i] = (t[i] > 0.0f && t[i] < 1.0f) ? (d_out * out_w[b_off + l1 + i] * 2.0f * t[i]) : 0.0f;
            }
        } else {
            for (uint32_t i = 0; i < H; i++) {
                float cul = std::min(1.0f, std::max(0.0f, u[i]));
                float cuh = std::min(1.0f, std::max(0.0f, u[H + i]));
                float ctl = std::min(1.0f, std::max(0.0f, t[i]));
                float cth = std::min(1.0f, std::max(0.0f, t[H + i]));
                g_out_w[b_off + i] += d_out * cul * cuh;
                g_out_w[b_off + H + i] += d_out * ctl * cth;
                float wu = d_out * out_w[b_off + i];
                float wt = d_out * out_w[b_off + H + i];
                du[i] = (u[i] > 0.0f && u[i] < 1.0f) ? (wu * cuh) : 0.0f;
                du[H + i] = (u[H + i] > 0.0f && u[H + i] < 1.0f) ? (wu * cul) : 0.0f;
                dt[i] = (t[i] > 0.0f && t[i] < 1.0f) ? (wt * cth) : 0.0f;
                dt[H + i] = (t[H + i] > 0.0f && t[H + i] < 1.0f) ? (wt * ctl) : 0.0f;
            }
        }

        for (uint32_t i = 0; i < l1; i++) g_ft_bias[i] += du[i] + dt[i];
        for (uint32_t j = 0; j < cnt; j++) {
            uint32_t uf = us_feats[p * MAX_FEATS + j];
            uint32_t tf = them_feats[p * MAX_FEATS + j];
            uint32_t w;
            size_t ur = row(uf, w), tr = row(tf, w);
            for (uint32_t i = 0; i < w; i++) {
                g_ft_eff[ur + i] += du[i];
                g_ft_eff[tr + i] += dt[i];
            }
        }
    }
    return static_cast<float>(total_loss);
}

static bool run_self_test(const std::string &shader_path) {
    std::printf("=== Running Metal NNUE Trainer Self-Test ===\n");
    struct TestCase { uint32_t arch; uint32_t l1; uint32_t K; float power; float scale_ratio; int thr; uint32_t width; };
    TestCase cases[] = {
        {0, 1024, 4, 2.0f, 1.0f, 0, 0},
        {0, 1024, 4, 2.0f, 1.0f, THR_ATTACKED, 0},
        {0, 1024, 4, 2.0f, 1.0f, THR_TYPES, 0},
        {0, 1024, 4, 2.0f, 1.0f, THR_TYPES, 512},
        {0, 1024, 4, 2.0f, 1.0f, THR_TYPES, 256},
        {0, 1024, 4, 2.0f, 1.0f, THR_FULL, 512},
        {0, 1024, 4, 2.6f, 400.0f / 155.0f, 0, 0},
        {1, 1536, 8, 2.6f, 400.0f / 155.0f, 0, 0},
    };

    // Synthetic 64 random legal-looking records
    std::mt19937_64 rng(12345);
    std::vector<BinaryRecord> recs(64);
    for (int p = 0; p < 64; p++) {
        std::memset(&recs[p], 0, sizeof(BinaryRecord));
        recs[p].board[4] = 6;   // e1 wK
        recs[p].board[60] = 12; // e8 bK
        int np = 6 + (rng() % 20);
        for (int k = 0; k < np; k++) {
            int sq = rng() % 64;
            if (recs[p].board[sq] != 0) continue;
            recs[p].board[sq] = 1 + (rng() % 12);
            if (recs[p].board[sq] == 6 || recs[p].board[sq] == 12) recs[p].board[sq] = 1;
        }
        recs[p].stm = rng() & 1;
        recs[p].eval = static_cast<int16_t>((static_cast<int>(rng() % 1000)) - 500);
        recs[p].flags = static_cast<uint8_t>(((1 + (rng() % 3)) << 1));
    }

    for (const auto &tc : cases) {
        Config cfg;
        cfg.shader_path = shader_path;
        cfg.arch_type = tc.arch;
        cfg.l1_size = tc.l1;
        cfg.king_buckets = tc.K;
        cfg.batch_size = 64;
        cfg.threats = tc.thr;
        cfg.thr_width = tc.width;

        MetalTrainer tr;
        if (!tr.init(cfg)) return false;
        tr.init_weights(777);

        // Add non-zero ft_buckets & ft_bias & out_b to test all branches
        std::mt19937_64 wrng(999);
        std::uniform_real_distribution<float> d(-0.2f, 0.2f);
        float *fb = static_cast<float *>([tr.buf_ft_buckets contents]);
        for (size_t i = 0; i < tc.K * NUM_FEATURES * tc.l1; i++) fb[i] = d(wrng) * 0.1f;
        float *tw = static_cast<float *>([tr.buf_ft_eff contents]) + static_cast<size_t>(tc.K) * NUM_FEATURES * tc.l1;
        for (size_t i = 0; i < tr.n_thr; i++) tw[i] = d(wrng) * 0.1f;
        float *bias = static_cast<float *>([tr.buf_ft_bias contents]);
        for (size_t i = 0; i < tc.l1; i++) bias[i] = 0.2f + d(wrng); // shift into (0, 1) active region
        float *ob = static_cast<float *>([tr.buf_out_b contents]);
        for (size_t i = 0; i < NUM_OUTPUT_BUCKETS; i++) ob[i] = d(wrng);
        tr.fold_sync();

        uint16_t *us = static_cast<uint16_t *>([tr.buf_val_us contents]);
        uint16_t *th = static_cast<uint16_t *>([tr.buf_val_them contents]);
        BatchMeta *meta = static_cast<BatchMeta *>([tr.buf_val_meta contents]);
        decode_batch(recs.data(), 64, us, th, meta, true, tc.K, 155.0f, 177.0f, 0.75f, false, tc.thr);
        std::memcpy([tr.buf_us[0] contents], us, 64 * MAX_FEATS * sizeof(uint16_t));
        std::memcpy([tr.buf_them[0] contents], th, 64 * MAX_FEATS * sizeof(uint16_t));
        std::memcpy([tr.buf_meta[0] contents], meta, 64 * sizeof(BatchMeta));

        // CPU reference
        std::vector<float> g_fe, g_fb, g_ow, g_ob, cpu_preds;
        float cpu_loss = cpu_fwd_bwd_ref(
            64, tc.l1, tc.K, tc.arch, tc.scale_ratio, tc.power,
            static_cast<const float *>([tr.buf_ft_eff contents]),
            static_cast<const float *>([tr.buf_ft_bias contents]),
            static_cast<const float *>([tr.buf_out_w contents]),
            static_cast<const float *>([tr.buf_out_b contents]),
            us, th, meta, g_fe, g_fb, g_ow, g_ob, cpu_preds, tr.n_thr, tr.thr_w
        );

        // GPU forward_val_sync check
        std::vector<float> gpu_preds(64);
        tr.forward_val_sync(64, tc.scale_ratio, gpu_preds.data());
        float max_pred_diff = 0.0f;
        for (int i = 0; i < 64; i++) max_pred_diff = std::max(max_pred_diff, std::fabs(cpu_preds[i] - gpu_preds[i]));

        // GPU fwd_bwd_kernel only (without AdamW yet, so we inspect raw gradients!)
        TrainParams tp{};
        tp.batch_size = 64;
        tp.l1_size = tc.l1;
        tp.king_buckets = tc.K;
        tp.arch_type = tc.arch;
        tp.out_dim = tr.out_dim;
        tp.pos_per_tg = 2;
        tp.scale_ratio = tc.scale_ratio;
        tp.loss_power = tc.power;
        tp.inv_batch = 1.0f / 64.0f;
        tp.num_features = NUM_FEATURES;
        tp.thr_base = tc.K * NUM_FEATURES;
        tp.thr_width = tr.thr_w;

        std::memset([tr.buf_loss_accum contents], 0, [tr.buf_loss_accum length]);
        id<MTLCommandBuffer> cb = [tr.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:tr.pso_fwd_bwd];
        [enc setBuffer:tr.buf_ft_eff offset:0 atIndex:0];
        [enc setBuffer:tr.buf_ft_bias offset:0 atIndex:1];
        [enc setBuffer:tr.buf_out_w offset:0 atIndex:2];
        [enc setBuffer:tr.buf_out_b offset:0 atIndex:3];
        [enc setBuffer:tr.buf_us[0] offset:0 atIndex:4];
        [enc setBuffer:tr.buf_them[0] offset:0 atIndex:5];
        [enc setBuffer:tr.buf_meta[0] offset:0 atIndex:6];
        [enc setBuffer:tr.buf_ft_eff_grad offset:0 atIndex:7];
        [enc setBuffer:tr.buf_ft_bias_grad offset:0 atIndex:8];
        [enc setBuffer:tr.buf_out_w_grad offset:0 atIndex:9];
        [enc setBuffer:tr.buf_out_b_grad offset:0 atIndex:10];
        [enc setBuffer:tr.buf_loss_accum offset:0 atIndex:11];
        [enc setBytes:&tp length:sizeof(tp) atIndex:12];
        uint32_t num_tgs = (64 + tp.pos_per_tg - 1) / tp.pos_per_tg;
        [enc dispatchThreadgroups:MTLSizeMake(num_tgs, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];

        const float *la = static_cast<const float *>([tr.buf_loss_accum contents]);
        float gpu_loss = 0.0f;
        for (uint32_t s = 0; s < STRIPE_COUNT; s++) gpu_loss += la[s];

        auto reduce_max_diff = [&](const std::vector<float> &cpu_g, id<MTLBuffer> gpu_b, uint32_t len, bool striped) {
            const float *gp = static_cast<const float *>([gpu_b contents]);
            float md = 0.0f;
            for (uint32_t i = 0; i < len; i++) {
                float gv = 0.0f;
                if (striped) {
                    for (uint32_t s = 0; s < STRIPE_COUNT; s++) gv += gp[s * len + i];
                } else {
                    gv = gp[i];
                }
                md = std::max(md, std::fabs(cpu_g[i] - gv));
            }
            return md;
        };

        float d_ob = reduce_max_diff(g_ob, tr.buf_out_b_grad, NUM_OUTPUT_BUCKETS, true);
        float d_ow = reduce_max_diff(g_ow, tr.buf_out_w_grad, NUM_OUTPUT_BUCKETS * tr.out_dim, true);
        float d_fb = reduce_max_diff(g_fb, tr.buf_ft_bias_grad, tc.l1, true);
        float d_fe = reduce_max_diff(g_fe, tr.buf_ft_eff_grad, static_cast<uint32_t>(g_fe.size()), false);
        float d_loss = std::fabs(cpu_loss - gpu_loss);

        std::printf("Case thr=%d/%u arch=%u L1=%u K=%u p=%.1f | pred_diff=%.2e loss_diff=%.2e | grad_diff: ob=%.2e ow=%.2e fb=%.2e fe=%.2e\n",
                    tc.thr, tr.thr_w, tc.arch, tc.l1, tc.K, tc.power, max_pred_diff, d_loss, d_ob, d_ow, d_fb, d_fe);

        if (max_pred_diff > 1e-5f || d_loss > 1e-5f || d_ob > 1e-4f || d_ow > 1e-4f || d_fb > 1e-4f || d_fe > 1e-4f) {
            std::fprintf(stderr, "FAIL: CPU vs Metal mismatch!\n");
            return false;
        }

        // Finite-difference check on cpu_fwd_bwd_ref (confirms gradient calculus itself!)
        const float eps = 1e-3f;
        std::vector<float> fe_copy(static_cast<size_t>(tc.K) * NUM_FEATURES * tc.l1 + tr.n_thr);
        std::memcpy(fe_copy.data(), [tr.buf_ft_eff contents], fe_copy.size() * sizeof(float));
        std::vector<float> fb_copy(tc.l1);
        std::memcpy(fb_copy.data(), [tr.buf_ft_bias contents], tc.l1 * sizeof(float));
        std::vector<float> ow_copy(NUM_OUTPUT_BUCKETS * tr.out_dim);
        std::memcpy(ow_copy.data(), [tr.buf_out_w contents], ow_copy.size() * sizeof(float));
        std::vector<float> ob_copy(NUM_OUTPUT_BUCKETS);
        std::memcpy(ob_copy.data(), [tr.buf_out_b contents], NUM_OUTPUT_BUCKETS * sizeof(float));

        std::vector<float> t1, t2, t3, t4, tp_vec;
        // Check a few out_w, ft_bias, and ft_eff entries
        float max_fd_err = 0.0f;
        for (int idx : {0, 17, 513}) {
            uint32_t ow_idx = meta[0].bucket * tr.out_dim + (idx % tr.out_dim);
            float orig = ow_copy[ow_idx];
            ow_copy[ow_idx] = orig + eps;
            float lp = cpu_fwd_bwd_ref(64, tc.l1, tc.K, tc.arch, tc.scale_ratio, tc.power, fe_copy.data(), fb_copy.data(), ow_copy.data(), ob_copy.data(), us, th, meta, t1, t2, t3, t4, tp_vec, tr.n_thr, tr.thr_w);
            ow_copy[ow_idx] = orig - eps;
            float lm = cpu_fwd_bwd_ref(64, tc.l1, tc.K, tc.arch, tc.scale_ratio, tc.power, fe_copy.data(), fb_copy.data(), ow_copy.data(), ob_copy.data(), us, th, meta, t1, t2, t3, t4, tp_vec, tr.n_thr, tr.thr_w);
            ow_copy[ow_idx] = orig;
            float fd = (lp - lm) / (2.0f * eps);
            max_fd_err = std::max(max_fd_err, std::fabs(fd - g_ow[ow_idx]));
        }
        for (int j = 0; j < 3; j++) {
            uint32_t f = us[(tc.thr && j) ? meta[0].feat_count - j : j], kb = tc.K * NUM_FEATURES;
            size_t fi = f < kb ? static_cast<size_t>(f) * tc.l1 + (j * 137) % tc.l1 : static_cast<size_t>(kb) * tc.l1 + static_cast<size_t>(f - kb) * tr.thr_w + (j * 137) % tr.thr_w;
            float orig = fe_copy[fi];
            fe_copy[fi] = orig + eps;
            float lp = cpu_fwd_bwd_ref(64, tc.l1, tc.K, tc.arch, tc.scale_ratio, tc.power, fe_copy.data(), fb_copy.data(), ow_copy.data(), ob_copy.data(), us, th, meta, t1, t2, t3, t4, tp_vec, tr.n_thr, tr.thr_w);
            fe_copy[fi] = orig - eps;
            float lm = cpu_fwd_bwd_ref(64, tc.l1, tc.K, tc.arch, tc.scale_ratio, tc.power, fe_copy.data(), fb_copy.data(), ow_copy.data(), ob_copy.data(), us, th, meta, t1, t2, t3, t4, tp_vec, tr.n_thr, tr.thr_w);
            fe_copy[fi] = orig;
            float fd = (lp - lm) / (2.0f * eps);
            max_fd_err = std::max(max_fd_err, std::fabs(fd - g_fe[fi]));
        }
        std::printf("  Finite-diff max error = %.2e\n", max_fd_err);
        if (max_fd_err > 5e-4f) {
            std::fprintf(stderr, "FAIL: Finite-diff gradient check failed!\n");
            return false;
        }
    }

    // Also test export_quantised on SCReLU L1=1024 K=4 -> /tmp/goob_selftest.bin
    {
        Config cfg;
        cfg.shader_path = shader_path;
        MetalTrainer tr;
        tr.init(cfg);
        tr.init_weights(123);
        tr.export_quantised("/tmp/goob_selftest.bin", true);
    }

    // Export non-trivial Pairwise L1=1536 K=4 test net -> /tmp/goob_pw1536_test.bin
    // and print exact integer reference evals for cross-ISA engine verification.
    {
        Config cfg;
        cfg.shader_path = shader_path;
        cfg.arch_type = 1;
        cfg.l1_size = 1536;
        cfg.king_buckets = 4;
        MetalTrainer tr;
        tr.init(cfg);
        tr.init_weights(2026);
        std::mt19937_64 prng(2026);
        std::uniform_real_distribution<float> dist(-0.25f, 0.25f);
        float *fb = static_cast<float *>([tr.buf_ft_buckets contents]);
        for (size_t i = 0; i < 4ULL * NUM_FEATURES * 1536; i++) fb[i] = dist(prng) * 0.2f;
        float *bias = static_cast<float *>([tr.buf_ft_bias contents]);
        for (size_t i = 0; i < 1536; i++) bias[i] = 0.25f + dist(prng);
        float *ow = static_cast<float *>([tr.buf_out_w contents]);
        for (size_t i = 0; i < NUM_OUTPUT_BUCKETS * 1536; i++) ow[i] = dist(prng) * 2.0f;
        float *ob = static_cast<float *>([tr.buf_out_b contents]);
        for (size_t i = 0; i < NUM_OUTPUT_BUCKETS; i++) ob[i] = dist(prng) * 0.2f;
        tr.export_quantised("/tmp/goob_pw1536_test.bin", true);

        // Read back quantized int16 weights and evaluate 3 FENs with exact engine integer math
        FILE *qf = std::fopen("/tmp/goob_pw1536_test.bin", "rb");
        std::vector<int16_t> q_ft_w(4ULL * NUM_FEATURES * 1536), q_ft_b(1536), q_ow(NUM_OUTPUT_BUCKETS * 1536), q_ob(NUM_OUTPUT_BUCKETS);
        std::fread(q_ft_w.data(), sizeof(int16_t), q_ft_w.size(), qf);
        std::fread(q_ft_b.data(), sizeof(int16_t), q_ft_b.size(), qf);
        std::fread(q_ow.data(), sizeof(int16_t), q_ow.size(), qf);
        std::fread(q_ob.data(), sizeof(int16_t), q_ob.size(), qf);
        std::fclose(qf);

        const char *test_fens[] = {
            "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
            "r1bqkb1r/pppp1ppp/2n2n2/4p3/2B1P3/5N2/PPPP1PPP/RNBQK2R w KQkq - 0 1",
            "2rq1rk1/pp1bnp1p/3p4/3Ppp2/8/6P1/PPNQPPBP/R4RK1 w - - 0 1"
        };
        for (const char *fen : test_fens) {
            BinaryRecord rec{};
            int rank = 7, file = 0;
            const char *p = fen;
            while (*p && *p != ' ') {
                if (*p == '/') { rank--; file = 0; }
                else if (*p >= '1' && *p <= '8') { file += (*p - '0'); }
                else {
                    const char *pc = "PNBRQKpnbrqk";
                    const char *hit = std::strchr(pc, *p);
                    if (hit) rec.board[rank * 8 + file] = static_cast<uint8_t>((hit - pc) + 1);
                    file++;
                }
                p++;
            }
            while (*p == ' ') p++;
            rec.stm = (*p == 'b') ? 1 : 0;
            uint16_t us[MAX_FEATS], th[MAX_FEATS];
            BatchMeta m{};
            decode_batch(&rec, 1, us, th, &m, true, 4, 400.0f, 400.0f, 1.0f);
            int H = 768;
            int32_t sum = 0;
            for (int side = 0; side < 2; side++) {
                const uint16_t *fs = (side == 0) ? us : th;
                std::vector<int16_t> acc(1536);
                for (int i = 0; i < 1536; i++) acc[i] = q_ft_b[i];
                for (uint8_t j = 0; j < m.feat_count; j++) {
                    for (int i = 0; i < 1536; i++) acc[i] = static_cast<int16_t>(acc[i] + q_ft_w[fs[j] * 1536 + i]);
                }
                const int16_t *wp = &q_ow[m.bucket * 1536 + side * H];
                for (int i = 0; i < H; i++) {
                    int32_t lo = std::max<int32_t>(0, std::min<int32_t>(255, acc[i]));
                    int32_t hi = std::max<int32_t>(0, std::min<int32_t>(255, acc[H + i]));
                    sum += lo * hi * static_cast<int32_t>(wp[i]);
                }
            }
            int32_t ev = ((sum / 255 + q_ob[m.bucket]) * 400) / (255 * 64);
            std::printf("  PW1536 RefEval(%s) = %d\n", fen, ev);
        }
    }

    std::printf("=== ALL SELF-TESTS PASSED ===\n");
    return true;
}

struct ValDataset {
    std::string path;
    std::string name;
    std::vector<BinaryRecord> recs;
    bool has_wdl = false;
};

static std::vector<ValDataset> load_vals(const std::vector<std::string> &paths, uint64_t limit) {
    std::vector<ValDataset> out;
    for (const auto &p : paths) {
        FILE *f = std::fopen(p.c_str(), "rb");
        if (!f) {
            std::fprintf(stderr, "FATAL: Cannot open val file %s\n", p.c_str());
            std::exit(1);
        }
        std::fseek(f, 0, SEEK_END);
        uint64_t total = static_cast<uint64_t>(std::ftell(f)) / sizeof(BinaryRecord);
        std::fseek(f, 0, SEEK_SET);
        uint64_t take = (limit > 0 && limit < total) ? limit : total;
        ValDataset vd;
        vd.path = p;
        auto slash = p.rfind('/');
        vd.name = (slash == std::string::npos) ? p : p.substr(slash + 1);
        vd.recs.resize(take);
        std::fread(vd.recs.data(), sizeof(BinaryRecord), take, f);
        std::fclose(f);
        for (size_t i = 0; i < std::min<size_t>(take, 10000); i++) {
            if (((vd.recs[i].flags >> 1) & 3) != 0) { vd.has_wdl = true; break; }
        }
        out.push_back(std::move(vd));
    }
    return out;
}

static double eval_val_mse(MetalTrainer &tr, const Config &cfg, const ValDataset &vd, bool pure_eval) {
    uint32_t B = cfg.batch_size;
    std::vector<float> preds(B);
    double sum_sq = 0.0;
    uint64_t n = vd.recs.size();
    uint16_t *us = static_cast<uint16_t *>([tr.buf_val_us contents]);
    uint16_t *th = static_cast<uint16_t *>([tr.buf_val_them contents]);
    BatchMeta *meta = static_cast<BatchMeta *>([tr.buf_val_meta contents]);
    float scale_ratio = cfg.engine_scale / cfg.cp_scale;

    for (uint64_t off = 0; off < n; off += B) {
        uint32_t cnt = static_cast<uint32_t>(std::min<uint64_t>(B, n - off));
        decode_batch(vd.recs.data() + off, cnt, us, th, meta, cfg.mirror, cfg.king_buckets,
                     cfg.cp_scale, cfg.base_cp_scale, cfg.wdl_lambda, pure_eval, cfg.threats);
        tr.forward_val_sync(cnt, scale_ratio, preds.data());
        for (uint32_t i = 0; i < cnt; i++) {
            double d = static_cast<double>(preds[i]) - static_cast<double>(meta[i].target);
            sum_sq += d * d;
        }
    }
    return sum_sq / static_cast<double>(n ? n : 1);
}

int main(int argc, char **argv) {
    @autoreleasepool {
        Config cfg;
        for (int i = 1; i < argc; i++) {
            std::string a = argv[i];
            if (a == "--self-test") cfg.self_test = true;
            else if (a == "--train" && i + 1 < argc) cfg.train_path = argv[++i];
            else if (a == "--val" && i + 1 < argc) cfg.val_paths.push_back(argv[++i]);
            else if (a == "--out-dir" && i + 1 < argc) cfg.out_dir = argv[++i];
            else if (a == "--resume" && i + 1 < argc) cfg.resume_path = argv[++i];
            else if (a == "--threats" && i + 1 < argc) cfg.threats = std::atoi(argv[++i]);
            else if (a == "--thr-width" && i + 1 < argc) cfg.thr_width = std::atoi(argv[++i]);
            else if (a == "--thr-lr-scale" && i + 1 < argc) cfg.thr_lr_scale = std::strtof(argv[++i], nullptr);
            else if (a == "--init-from" && i + 1 < argc) cfg.init_path = argv[++i];
            else if (a == "--shader" && i + 1 < argc) cfg.shader_path = argv[++i];
            else if (a == "--arch" && i + 1 < argc) {
                std::string v = argv[++i];
                cfg.arch_type = (v == "pairwise") ? 1 : 0;
            }
            else if (a == "--l1" && i + 1 < argc) cfg.l1_size = std::atoi(argv[++i]);
            else if (a == "--king-buckets" && i + 1 < argc) cfg.king_buckets = std::atoi(argv[++i]);
            else if (a == "--mirror" && i + 1 < argc) cfg.mirror = std::atoi(argv[++i]) != 0;
            else if (a == "--batch-size" && i + 1 < argc) cfg.batch_size = std::atoi(argv[++i]);
            else if (a == "--total-samples" && i + 1 < argc) cfg.total_samples = std::strtoull(argv[++i], nullptr, 10);
            else if (a == "--lr" && i + 1 < argc) cfg.lr = std::strtof(argv[++i], nullptr);
            else if (a == "--lr-min" && i + 1 < argc) cfg.lr_min = std::strtof(argv[++i], nullptr);
            else if (a == "--warmup-frac" && i + 1 < argc) cfg.warmup_frac = std::strtof(argv[++i], nullptr);
            else if (a == "--weight-decay" && i + 1 < argc) cfg.weight_decay = std::strtof(argv[++i], nullptr);
            else if (a == "--bucket-decay" && i + 1 < argc) cfg.bucket_decay = std::strtof(argv[++i], nullptr);
            else if (a == "--ft-lr-scale" && i + 1 < argc) cfg.ft_lr_scale = std::strtof(argv[++i], nullptr);
            else if (a == "--clip" && i + 1 < argc) cfg.clip_limit = std::strtof(argv[++i], nullptr);
            else if (a == "--cp-scale" && i + 1 < argc) cfg.cp_scale = std::strtof(argv[++i], nullptr);
            else if (a == "--base-cp-scale" && i + 1 < argc) cfg.base_cp_scale = std::strtof(argv[++i], nullptr);
            else if (a == "--engine-scale" && i + 1 < argc) cfg.engine_scale = std::strtof(argv[++i], nullptr);
            else if (a == "--wdl-lambda" && i + 1 < argc) cfg.wdl_lambda = std::strtof(argv[++i], nullptr);
            else if (a == "--loss-power" && i + 1 < argc) cfg.loss_power = std::strtof(argv[++i], nullptr);
            else if (a == "--pos-per-tg" && i + 1 < argc) cfg.pos_per_tg = std::atoi(argv[++i]);
            else if (a == "--seed" && i + 1 < argc) cfg.seed = std::strtoull(argv[++i], nullptr, 10);
            else if (a == "--val-every" && i + 1 < argc) cfg.val_every = std::strtoull(argv[++i], nullptr, 10);
            else if (a == "--save-every" && i + 1 < argc) cfg.save_every = std::strtoull(argv[++i], nullptr, 10);
            else if (a == "--log-every" && i + 1 < argc) cfg.log_every = std::strtoull(argv[++i], nullptr, 10);
            else if (a == "--val-limit" && i + 1 < argc) cfg.val_limit = std::strtoull(argv[++i], nullptr, 10);
            else if (a == "--bench" && i + 1 < argc) cfg.bench_samples = std::strtoull(argv[++i], nullptr, 10);
            else {
                std::fprintf(stderr, "Unknown arg: %s\n", a.c_str());
                return 1;
            }
        }

        if (cfg.self_test) {
            return run_self_test(cfg.shader_path) ? 0 : 1;
        }

        if (cfg.train_path.empty() || cfg.out_dir.empty()) {
            std::fprintf(stderr, "FATAL: --train and --out-dir are required (or --self-test)\n");
            return 1;
        }
        if (cfg.l1_size % 512 != 0 || cfg.l1_size > 2048) {
            std::fprintf(stderr, "FATAL: --l1 must be 512, 1024, 1536, or 2048\n");
            return 1;
        }

        if (cfg.ft_lr_scale < 0.0f) {
            cfg.ft_lr_scale = (cfg.king_buckets > 1) ? 0.5f : 1.0f;
        }
        if (cfg.thr_width && cfg.thr_width != 256 && cfg.thr_width != 512 && cfg.thr_width != cfg.l1_size) {
            std::fprintf(stderr, "FATAL: --thr-width must be 256, 512 or --l1\n");
            return 1;
        }
        mkdir_p(cfg.out_dir);

        MetalTrainer tr;
        if (!tr.init(cfg)) return 1;
        std::printf("Metal Device: %s | arch=%s L1=%u K=%u mirror=%d B=%u P=%u\n",
                    [[tr.device name] UTF8String],
                    cfg.arch_type == 0 ? "SCReLU" : "PairwiseCReLU",
                    cfg.l1_size, cfg.king_buckets, cfg.mirror ? 1 : 0, cfg.batch_size, cfg.pos_per_tg);

        uint64_t start_step = 0;
        uint64_t run_seed = cfg.seed;
        if (!cfg.resume_path.empty()) {
            if (!tr.load_checkpoint(cfg.resume_path, start_step, run_seed)) {
                std::fprintf(stderr, "FATAL: Failed to load checkpoint %s\n", cfg.resume_path.c_str());
                return 1;
            }
            std::printf("Resumed from %s at step %llu\n", cfg.resume_path.c_str(), (unsigned long long)start_step);
        } else if (!cfg.init_path.empty()) {
            uint64_t s0 = 0, r0 = 0;
            if (!tr.load_checkpoint(cfg.init_path, s0, r0, true)) {
                std::fprintf(stderr, "FATAL: Failed to warm start from %s\n", cfg.init_path.c_str());
                return 1;
            }
            std::printf("Warm start from %s (weights only)\n", cfg.init_path.c_str());
        } else {
            tr.init_weights(run_seed);
        }
        if (cfg.threats) std::printf("Threat set %d: %u features, up to %u inputs per side, lr x%.2f, %u neurons\n",
                                     cfg.threats, threat_dims(cfg.threats), MAX_FEATS, cfg.thr_lr_scale, tr.thr_w);

        FILE *train_fp = std::fopen(cfg.train_path.c_str(), "rb");
        if (!train_fp) {
            std::fprintf(stderr, "FATAL: Cannot open train file %s\n", cfg.train_path.c_str());
            return 1;
        }
        struct stat st{};
        stat(cfg.train_path.c_str(), &st);
        uint64_t total_records = static_cast<uint64_t>(st.st_size) / sizeof(BinaryRecord);
        uint64_t batches_per_epoch = total_records / cfg.batch_size;
        if (batches_per_epoch == 0) {
            std::fprintf(stderr, "FATAL: Train file smaller than batch_size\n");
            return 1;
        }

        uint64_t target_samples = (cfg.bench_samples > 0) ? cfg.bench_samples : cfg.total_samples;
        uint64_t total_steps = target_samples / cfg.batch_size;
        uint64_t warmup_steps = static_cast<uint64_t>(std::round(static_cast<double>(total_steps) * cfg.warmup_frac));

        std::printf("Dataset: %s (%llu records, %llu batches/epoch) | target=%llu steps (%.2f epochs)\n",
                    cfg.train_path.c_str(), (unsigned long long)total_records,
                    (unsigned long long)batches_per_epoch, (unsigned long long)total_steps,
                    static_cast<double>(total_steps) / static_cast<double>(batches_per_epoch));
        std::printf("Loss: power=%.2f | cp_scale=%.1f base_cp_scale=%.1f engine_scale=%.1f (ratio=%.4f) | wdl_lambda=%.2f | ft_lr_scale=%.2f wd=%.4f bd=%.4f\n",
                    cfg.loss_power, cfg.cp_scale, cfg.base_cp_scale, cfg.engine_scale,
                    cfg.engine_scale / cfg.cp_scale, cfg.wdl_lambda,
                    cfg.ft_lr_scale, cfg.weight_decay, cfg.bucket_decay);

        auto vals = load_vals(cfg.val_paths, cfg.val_limit);

        // Background prefetch thread reading contiguous batches in per-epoch random block permutation
        struct BatchSlot {
            bool ready = false;
            bool eof = false;
        };
        BatchSlot slots[2];
        std::mutex mtx;
        std::condition_variable cv_prod, cv_cons;
        bool stop_loader = false;

        std::thread loader([&]() {
            std::vector<BinaryRecord> raw(cfg.batch_size);
            uint64_t epoch = start_step / batches_per_epoch;
            uint64_t pos_in_epoch = start_step % batches_per_epoch;
            std::vector<uint64_t> block_order(batches_per_epoch);

            auto build_perm = [&](uint64_t ep) {
                for (uint64_t i = 0; i < batches_per_epoch; i++) block_order[i] = i;
                std::mt19937_64 prng(run_seed * 1000003ULL + ep + 1ULL);
                std::shuffle(block_order.begin(), block_order.end(), prng);
            };
            build_perm(epoch);

            int s = static_cast<int>(start_step & 1);
            for (uint64_t step = start_step; step < total_steps; step++) {
                if (pos_in_epoch >= batches_per_epoch) {
                    epoch++;
                    pos_in_epoch = 0;
                    build_perm(epoch);
                }
                uint64_t blk = block_order[pos_in_epoch++];
                uint64_t byte_off = blk * cfg.batch_size * sizeof(BinaryRecord);
                fseeko(train_fp, static_cast<off_t>(byte_off), SEEK_SET);
                size_t got = std::fread(raw.data(), sizeof(BinaryRecord), cfg.batch_size, train_fp);
                if (got != cfg.batch_size) {
                    std::fprintf(stderr, "FATAL: Short read at blk %llu\n", (unsigned long long)blk);
                    std::exit(1);
                }

                {
                    std::unique_lock<std::mutex> lk(mtx);
                    cv_prod.wait(lk, [&]() { return stop_loader || !slots[s].ready; });
                    if (stop_loader) break;
                }

                uint16_t *us = static_cast<uint16_t *>([tr.buf_us[s] contents]);
                uint16_t *th = static_cast<uint16_t *>([tr.buf_them[s] contents]);
                BatchMeta *meta = static_cast<BatchMeta *>([tr.buf_meta[s] contents]);
                decode_batch(raw.data(), cfg.batch_size, us, th, meta, cfg.mirror, cfg.king_buckets,
                             cfg.cp_scale, cfg.base_cp_scale, cfg.wdl_lambda, false, cfg.threats);

                {
                    std::lock_guard<std::mutex> lk(mtx);
                    slots[s].ready = true;
                }
                cv_cons.notify_one();
                s ^= 1;
            }
        });

        std::string curve_path = cfg.out_dir + "/curve.csv";
        FILE *curve_fp = nullptr;
        if (cfg.bench_samples == 0 && !vals.empty()) {
            bool exists = (stat(curve_path.c_str(), &st) == 0);
            curve_fp = std::fopen(curve_path.c_str(), exists ? "a" : "w");
            if (!exists && curve_fp) {
                std::fprintf(curve_fp, "step,samples,lr,train_loss");
                for (const auto &v : vals) {
                    std::fprintf(curve_fp, ",%s_mse", v.name.c_str());
                    if (v.has_wdl) std::fprintf(curve_fp, ",%s_eval_mse", v.name.c_str());
                }
                std::fprintf(curve_fp, "\n");
                std::fflush(curve_fp);
            }
        }

        auto t_start = std::chrono::steady_clock::now();
        auto t_win = t_start;
        id<MTLCommandBuffer> inflight_cb = nil;
        int inflight_slot = -1;
        double last_avg_loss = 0.0;
        uint64_t last_log_step = start_step;

        for (uint64_t step = start_step; step < total_steps; step++) {
            int s = static_cast<int>(step & 1);
            {
                std::unique_lock<std::mutex> lk(mtx);
                cv_cons.wait(lk, [&]() { return slots[s].ready; });
            }

            // Compute LR (linear warmup + cosine decay)
            double cur_lr;
            if (warmup_steps > 0 && step < warmup_steps) {
                cur_lr = cfg.lr * static_cast<double>(step + 1) / static_cast<double>(warmup_steps);
            } else {
                double denom = std::max<double>(1.0, static_cast<double>(total_steps - warmup_steps));
                double prog = std::min(1.0, static_cast<double>(step - warmup_steps) / denom);
                cur_lr = cfg.lr_min + 0.5 * (cfg.lr - cfg.lr_min) * (1.0 + std::cos(M_PI * prog));
            }

            TrainParams tp{};
            tp.batch_size = cfg.batch_size;
            tp.l1_size = cfg.l1_size;
            tp.king_buckets = cfg.king_buckets;
            tp.arch_type = cfg.arch_type;
            tp.out_dim = tr.out_dim;
            tp.pos_per_tg = cfg.pos_per_tg;
            tp.scale_ratio = cfg.engine_scale / cfg.cp_scale;
            tp.loss_power = cfg.loss_power;
            tp.inv_batch = 1.0f / static_cast<float>(cfg.batch_size);
            tp.lr = static_cast<float>(cur_lr);
            tp.beta1 = 0.9f;
            tp.beta2 = 0.999f;
            tp.eps = 1e-8f;
            uint64_t t_adam = step + 1;
            tp.bc1 = 1.0f - static_cast<float>(std::pow(0.9, static_cast<double>(t_adam)));
            tp.bc2 = 1.0f - static_cast<float>(std::pow(0.999, static_cast<double>(t_adam)));
            tp.weight_decay = cfg.weight_decay;
            tp.bucket_decay = cfg.bucket_decay;
            tp.clip_limit = cfg.clip_limit;
            tp.num_features = NUM_FEATURES;
            tp.ft_lr_scale = cfg.ft_lr_scale;
            tp.thr_base = cfg.king_buckets * NUM_FEATURES;
            tp.thr_width = tr.thr_w;

            id<MTLCommandBuffer> cb = tr.encode_step(s, tp);

            // Wait for previous step (so prev slot can be refilled while current runs)
            if (inflight_cb != nil) {
                [inflight_cb waitUntilCompleted];
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    slots[inflight_slot].ready = false;
                }
                cv_prod.notify_one();
            }
            inflight_cb = cb;
            inflight_slot = s;

            uint64_t done_step = step + 1;
            bool need_log = (cfg.log_every > 0 && (done_step % cfg.log_every == 0 || done_step == total_steps));
            bool need_val = (cfg.bench_samples == 0 && cfg.val_every > 0 && !vals.empty() &&
                             (done_step % cfg.val_every == 0 || done_step == total_steps));
            bool need_save = (cfg.bench_samples == 0 && cfg.save_every > 0 &&
                              (done_step % cfg.save_every == 0 || done_step == total_steps));

            if (need_log || need_val || need_save) {
                [inflight_cb waitUntilCompleted];
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    slots[inflight_slot].ready = false;
                }
                cv_prod.notify_one();
                inflight_cb = nil;
                inflight_slot = -1;

                if (need_log) {
                    float *la = static_cast<float *>([tr.buf_loss_accum contents]);
                    double sum_loss = 0.0;
                    for (uint32_t k = 0; k < STRIPE_COUNT; k++) {
                        sum_loss += static_cast<double>(la[k]);
                        la[k] = 0.0f;
                    }
                    uint64_t n_log = done_step - last_log_step;
                    last_log_step = done_step;
                    last_avg_loss = sum_loss / static_cast<double>(n_log ? n_log : 1);

                    auto now = std::chrono::steady_clock::now();
                    double dt_win = std::chrono::duration<double>(now - t_win).count();
                    double dt_tot = std::chrono::duration<double>(now - t_start).count();
                    double pos_s = static_cast<double>(n_log * cfg.batch_size) / std::max(1e-6, dt_win);
                    t_win = now;

                    std::printf("Step %6llu/%llu (%5.1f%%) | samples=%6.2fM | lr=%.2e | loss=%.6f | %.0f pos/s | %.1fs\n",
                                (unsigned long long)done_step, (unsigned long long)total_steps,
                                100.0 * static_cast<double>(done_step) / static_cast<double>(total_steps),
                                static_cast<double>(done_step * cfg.batch_size) / 1e6,
                                cur_lr, last_avg_loss, pos_s, dt_tot);
                    std::fflush(stdout);
                }

                if (need_val) {
                    std::printf("  Val:");
                    if (curve_fp) std::fprintf(curve_fp, "%llu,%llu,%.6g,%.8g",
                                               (unsigned long long)done_step,
                                               (unsigned long long)(done_step * cfg.batch_size),
                                               cur_lr, last_avg_loss);
                    for (const auto &v : vals) {
                        double mse = eval_val_mse(tr, cfg, v, false);
                        std::printf(" %s=%.6f", v.name.c_str(), mse);
                        if (curve_fp) std::fprintf(curve_fp, ",%.8g", mse);
                        if (v.has_wdl) {
                            double emse = eval_val_mse(tr, cfg, v, true);
                            std::printf("(eval %.6f)", emse);
                            if (curve_fp) std::fprintf(curve_fp, ",%.8g", emse);
                        }
                    }
                    std::printf("\n");
                    std::fflush(stdout);
                    if (curve_fp) {
                        std::fprintf(curve_fp, "\n");
                        std::fflush(curve_fp);
                    }
                    // Weight health summary
                    const float *fe_p = static_cast<const float *>([tr.buf_ft_eff contents]);
                    const float *fb_p = static_cast<const float *>([tr.buf_ft_bias contents]);
                    const float *ow_p = static_cast<const float *>([tr.buf_out_w contents]);
                    size_t n_fe = static_cast<size_t>(cfg.king_buckets) * NUM_FEATURES * cfg.l1_size;
                    size_t n_ow = static_cast<size_t>(NUM_OUTPUT_BUCKETS) * tr.out_dim;
                    double s_fe = 0.0, s_fb = 0.0, s_fb2 = 0.0, s_ow = 0.0;
                    float max_ow = 0.0f;
                    for (size_t k = 0; k < n_fe; k++) s_fe += static_cast<double>(fe_p[k]) * fe_p[k];
                    for (size_t k = 0; k < cfg.l1_size; k++) {
                        s_fb += fb_p[k];
                        s_fb2 += static_cast<double>(fb_p[k]) * fb_p[k];
                    }
                    for (size_t k = 0; k < n_ow; k++) {
                        s_ow += static_cast<double>(ow_p[k]) * ow_p[k];
                        max_ow = std::max(max_ow, std::fabs(ow_p[k]));
                    }
                    std::printf("  Weights: ft_rms=%.4f ft_b_mean=%.4f ft_b_rms=%.4f ow_rms=%.4f max|ow|=%.4f\n",
                                std::sqrt(s_fe / n_fe), s_fb / cfg.l1_size, std::sqrt(s_fb2 / cfg.l1_size),
                                std::sqrt(s_ow / n_ow), max_ow);
                    std::fflush(stdout);
                }

                if (need_save) {
                    tr.save_checkpoint(cfg.out_dir + "/last.ckpt", done_step, run_seed);
                }
            }
        }

        if (inflight_cb != nil) {
            [inflight_cb waitUntilCompleted];
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            stop_loader = true;
        }
        cv_prod.notify_all();
        loader.join();

        auto t_end = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(t_end - t_start).count();
        double total_pos = static_cast<double>((total_steps - start_step) * cfg.batch_size);
        std::printf("Finished %llu steps (%.2fM samples) in %.2fs -> avg %.0f pos/s\n",
                    (unsigned long long)(total_steps - start_step), total_pos / 1e6, elapsed,
                    total_pos / std::max(1e-6, elapsed));

        if (cfg.bench_samples == 0) {
            tr.export_quantised(cfg.out_dir + "/quantised.bin", cfg.mirror);
        }
        if (curve_fp) std::fclose(curve_fp);
        std::fclose(train_fp);
    }
    return 0;
}
