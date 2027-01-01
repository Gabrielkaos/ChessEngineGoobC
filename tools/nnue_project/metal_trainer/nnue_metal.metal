// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes

#include <metal_stdlib>
using namespace metal;

#ifndef MAX_FEATS_N
#define MAX_FEATS_N 32
#endif
constant uint MAX_FEATS = MAX_FEATS_N;
constant uint STRIPE_COUNT = 32;
constant uint NUM_OUTPUT_BUCKETS = 8;

struct TrainParams {
    uint batch_size;
    uint l1_size;        // 1024 or 1536 (must be multiple of 512)
    uint king_buckets;   // 4, 8, 12, etc.
    uint arch_type;      // 0 = SCReLU, 1 = Pairwise CReLU
    uint out_dim;        // 2*L1 for SCReLU, L1 for Pairwise
    uint pos_per_tg;     // positions per threadgroup (1, 2, 4, 8)
    float scale_ratio;   // engine_scale / cp_scale
    float loss_power;    // 2.0 or 2.6
    float inv_batch;     // 1.0f / batch_size
    float lr;
    float beta1;
    float beta2;
    float eps;
    float bc1;           // 1.0f - pow(beta1, step)
    float bc2;           // 1.0f - pow(beta2, step)
    float weight_decay;
    float bucket_decay;
    float clip_limit;
    uint num_features;   // 768
    float ft_lr_scale;
    uint thr_base;       // first threat feature index (K * 768)
    uint thr_width;      // threat rows feed neurons 0..thr_width-1
};

struct BatchMeta {
    uint8_t feat_count;
    uint8_t bucket;
    uint16_t pieces;     // features 0..pieces-1 are piece rows, the rest threat rows
    float target;
};

// Pre-fold ft_shared + ft_buckets -> ft_eff
kernel void fold_ft(
    device const float *ft_shared [[buffer(0)]],
    device const float *ft_buckets [[buffer(1)]],
    device float *ft_eff [[buffer(2)]],
    constant TrainParams &p [[buffer(3)]],
    uint gid [[thread_position_in_grid]]
) {
    uint per_bkt = p.num_features * p.l1_size;
    uint total = p.king_buckets * per_bkt;
    if (gid >= total) return;
    uint f_idx = gid % per_bkt;
    ft_eff[gid] = ft_shared[f_idx] + ft_buckets[gid];
}

// Forward-only kernel for validation
kernel void forward_val_kernel(
    device const float *ft_eff [[buffer(0)]],
    device const float *ft_bias [[buffer(1)]],
    device const float *out_w [[buffer(2)]],
    device const float *out_b [[buffer(3)]],
    device const uint16_t *us_feats [[buffer(4)]],
    device const uint16_t *them_feats [[buffer(5)]],
    device const BatchMeta *meta [[buffer(6)]],
    device float *preds_out [[buffer(7)]],
    constant TrainParams &p [[buffer(8)]],
    uint tgid [[threadgroup_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]],
    uint simd_lane [[thread_index_in_simdgroup]],
    uint simd_id [[simdgroup_index_in_threadgroup]]
) {
    uint pos = tgid;
    if (pos >= p.batch_size) return;

    threadgroup uint16_t tg_us[MAX_FEATS];
    threadgroup uint16_t tg_them[MAX_FEATS];
    threadgroup float tg_sum[8];

    uint count = meta[pos].feat_count;
    uint pieces = meta[pos].pieces;
    uint T0 = p.thr_base * p.l1_size;
    uint bucket = meta[pos].bucket;
    if (tid < count) {
        tg_us[tid] = us_feats[pos * MAX_FEATS + tid];
        tg_them[tid] = them_feats[pos * MAX_FEATS + tid];
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    uint L1 = p.l1_size;
    uint H = L1 >> 1;
    uint E = H >> 8; // H / 256 (2 for L1=1024, 3 for L1=1536)
    uint b_off = bucket * p.out_dim;

    float partial = 0.0f;
    for (uint k = 0; k < E; k++) {
        uint idx_lo = tid + k * 256;
        uint idx_hi = H + idx_lo;

        float u_lo = ft_bias[idx_lo];
        float u_hi = ft_bias[idx_hi];
        float t_lo = u_lo;
        float t_hi = u_hi;

        if (idx_lo < p.thr_width) for (uint j = pieces; j < count; j++) {
            uint uf = T0 + (uint(tg_us[j]) - p.thr_base) * p.thr_width;
            uint tf = T0 + (uint(tg_them[j]) - p.thr_base) * p.thr_width;
            u_lo += ft_eff[uf + idx_lo];
            t_lo += ft_eff[tf + idx_lo];
            if (idx_hi < p.thr_width) {
                u_hi += ft_eff[uf + idx_hi];
                t_hi += ft_eff[tf + idx_hi];
            }
        }
        for (uint j = 0; j < pieces; j++) {
            uint uf = uint(tg_us[j]) * L1;
            uint tf = uint(tg_them[j]) * L1;
            u_lo += ft_eff[uf + idx_lo];
            u_hi += ft_eff[uf + idx_hi];
            t_lo += ft_eff[tf + idx_lo];
            t_hi += ft_eff[tf + idx_hi];
        }

        if (p.arch_type == 0) {
            float cu_lo = clamp(u_lo, 0.0f, 1.0f);
            float cu_hi = clamp(u_hi, 0.0f, 1.0f);
            float ct_lo = clamp(t_lo, 0.0f, 1.0f);
            float ct_hi = clamp(t_hi, 0.0f, 1.0f);
            partial += (cu_lo * cu_lo) * out_w[b_off + idx_lo]
                     + (cu_hi * cu_hi) * out_w[b_off + idx_hi]
                     + (ct_lo * ct_lo) * out_w[b_off + L1 + idx_lo]
                     + (ct_hi * ct_hi) * out_w[b_off + L1 + idx_hi];
        } else {
            float cu_lo = clamp(u_lo, 0.0f, 1.0f);
            float cu_hi = clamp(u_hi, 0.0f, 1.0f);
            float ct_lo = clamp(t_lo, 0.0f, 1.0f);
            float ct_hi = clamp(t_hi, 0.0f, 1.0f);
            partial += (cu_lo * cu_hi) * out_w[b_off + idx_lo]
                     + (ct_lo * ct_hi) * out_w[b_off + H + idx_lo];
        }
    }

    float s = simd_sum(partial);
    if (simd_lane == 0) {
        tg_sum[simd_id] = s;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    if (tid == 0) {
        float logit = out_b[bucket];
        for (uint i = 0; i < 8; i++) logit += tg_sum[i];
        preds_out[pos] = 1.0f / (1.0f + exp(-logit * p.scale_ratio));
    }
}

// Fused Forward + Backward kernel (handles P positions per threadgroup)
kernel void fwd_bwd_kernel(
    device const float *ft_eff [[buffer(0)]],
    device const float *ft_bias [[buffer(1)]],
    device const float *out_w [[buffer(2)]],
    device const float *out_b [[buffer(3)]],
    device const uint16_t *us_feats [[buffer(4)]],
    device const uint16_t *them_feats [[buffer(5)]],
    device const BatchMeta *meta [[buffer(6)]],
    device atomic_float *ft_eff_grad [[buffer(7)]],
    device atomic_float *ft_bias_grad [[buffer(8)]],
    device atomic_float *out_w_grad [[buffer(9)]],
    device atomic_float *out_b_grad [[buffer(10)]],
    device atomic_float *loss_accum [[buffer(11)]],
    constant TrainParams &p [[buffer(12)]],
    uint tgid [[threadgroup_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]],
    uint simd_lane [[thread_index_in_simdgroup]],
    uint simd_id [[simdgroup_index_in_threadgroup]]
) {
    threadgroup uint16_t tg_us[MAX_FEATS];
    threadgroup uint16_t tg_them[MAX_FEATS];
    threadgroup float tg_sum[8];
    threadgroup float tg_dout;

    uint L1 = p.l1_size;
    uint H = L1 >> 1;
    uint E = H >> 8; // max 4 supported (up to L1 = 2048)
    uint stripe = tgid & (STRIPE_COUNT - 1);
    uint start_pos = tgid * p.pos_per_tg;
    uint end_pos = min(start_pos + p.pos_per_tg, p.batch_size);

    for (uint pos = start_pos; pos < end_pos; pos++) {
        uint count = meta[pos].feat_count;
        uint pieces = meta[pos].pieces;
        uint T0 = p.thr_base * p.l1_size;
        uint bucket = meta[pos].bucket;
        float target = meta[pos].target;

        if (tid < count) {
            tg_us[tid] = us_feats[pos * MAX_FEATS + tid];
            tg_them[tid] = them_feats[pos * MAX_FEATS + tid];
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);

        float u_lo[4], u_hi[4], t_lo[4], t_hi[4];
        float partial = 0.0f;
        uint b_off = bucket * p.out_dim;

        for (uint k = 0; k < E; k++) {
            uint idx_lo = tid + k * 256;
            uint idx_hi = H + idx_lo;

            float ul = ft_bias[idx_lo];
            float uh = ft_bias[idx_hi];
            float tl = ul;
            float th = uh;

            if (idx_lo < p.thr_width) for (uint j = pieces; j < count; j++) {
                uint uf = T0 + (uint(tg_us[j]) - p.thr_base) * p.thr_width;
                uint tf = T0 + (uint(tg_them[j]) - p.thr_base) * p.thr_width;
                ul += ft_eff[uf + idx_lo];
                tl += ft_eff[tf + idx_lo];
                if (idx_hi < p.thr_width) {
                    uh += ft_eff[uf + idx_hi];
                    th += ft_eff[tf + idx_hi];
                }
            }
            for (uint j = 0; j < pieces; j++) {
                uint uf = uint(tg_us[j]) * L1;
                uint tf = uint(tg_them[j]) * L1;
                ul += ft_eff[uf + idx_lo];
                uh += ft_eff[uf + idx_hi];
                tl += ft_eff[tf + idx_lo];
                th += ft_eff[tf + idx_hi];
            }

            u_lo[k] = ul;
            u_hi[k] = uh;
            t_lo[k] = tl;
            t_hi[k] = th;

            if (p.arch_type == 0) {
                float cu_lo = clamp(ul, 0.0f, 1.0f);
                float cu_hi = clamp(uh, 0.0f, 1.0f);
                float ct_lo = clamp(tl, 0.0f, 1.0f);
                float ct_hi = clamp(th, 0.0f, 1.0f);
                partial += (cu_lo * cu_lo) * out_w[b_off + idx_lo]
                         + (cu_hi * cu_hi) * out_w[b_off + idx_hi]
                         + (ct_lo * ct_lo) * out_w[b_off + L1 + idx_lo]
                         + (ct_hi * ct_hi) * out_w[b_off + L1 + idx_hi];
            } else {
                float cu_lo = clamp(ul, 0.0f, 1.0f);
                float cu_hi = clamp(uh, 0.0f, 1.0f);
                float ct_lo = clamp(tl, 0.0f, 1.0f);
                float ct_hi = clamp(th, 0.0f, 1.0f);
                partial += (cu_lo * cu_hi) * out_w[b_off + idx_lo]
                         + (ct_lo * ct_hi) * out_w[b_off + H + idx_lo];
            }
        }

        float s = simd_sum(partial);
        if (simd_lane == 0) {
            tg_sum[simd_id] = s;
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);

        if (tid == 0) {
            float logit = out_b[bucket];
            for (uint i = 0; i < 8; i++) logit += tg_sum[i];
            float pred = 1.0f / (1.0f + exp(-logit * p.scale_ratio));
            float diff = pred - target;
            float adiff = fabs(diff);
            float loss = (p.loss_power == 2.0f) ? (diff * diff) : pow(adiff, p.loss_power);
            float dloss_dpred = (p.loss_power == 2.0f)
                                ? (2.0f * diff)
                                : (p.loss_power * pow(adiff + 1e-12f, p.loss_power - 1.0f) * (diff >= 0.0f ? 1.0f : -1.0f));
            float d_out = dloss_dpred * pred * (1.0f - pred) * p.scale_ratio * p.inv_batch;
            tg_dout = d_out;

            atomic_fetch_add_explicit(&loss_accum[stripe], loss * p.inv_batch, memory_order_relaxed);
            atomic_fetch_add_explicit(&out_b_grad[stripe * NUM_OUTPUT_BUCKETS + bucket], d_out, memory_order_relaxed);
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);

        float d_out = tg_dout;
        uint ow_base = stripe * (NUM_OUTPUT_BUCKETS * p.out_dim) + b_off;
        uint fb_base = stripe * L1;

        for (uint k = 0; k < E; k++) {
            uint idx_lo = tid + k * 256;
            uint idx_hi = H + idx_lo;

            float ul = u_lo[k];
            float uh = u_hi[k];
            float tl = t_lo[k];
            float th = t_hi[k];

            float du_lo, du_hi, dt_lo, dt_hi;

            if (p.arch_type == 0) {
                float cu_lo = clamp(ul, 0.0f, 1.0f);
                float cu_hi = clamp(uh, 0.0f, 1.0f);
                float ct_lo = clamp(tl, 0.0f, 1.0f);
                float ct_hi = clamp(th, 0.0f, 1.0f);

                atomic_fetch_add_explicit(&out_w_grad[ow_base + idx_lo], d_out * (cu_lo * cu_lo), memory_order_relaxed);
                atomic_fetch_add_explicit(&out_w_grad[ow_base + idx_hi], d_out * (cu_hi * cu_hi), memory_order_relaxed);
                atomic_fetch_add_explicit(&out_w_grad[ow_base + L1 + idx_lo], d_out * (ct_lo * ct_lo), memory_order_relaxed);
                atomic_fetch_add_explicit(&out_w_grad[ow_base + L1 + idx_hi], d_out * (ct_hi * ct_hi), memory_order_relaxed);

                du_lo = (ul > 0.0f && ul < 1.0f) ? (d_out * out_w[b_off + idx_lo] * 2.0f * ul) : 0.0f;
                du_hi = (uh > 0.0f && uh < 1.0f) ? (d_out * out_w[b_off + idx_hi] * 2.0f * uh) : 0.0f;
                dt_lo = (tl > 0.0f && tl < 1.0f) ? (d_out * out_w[b_off + L1 + idx_lo] * 2.0f * tl) : 0.0f;
                dt_hi = (th > 0.0f && th < 1.0f) ? (d_out * out_w[b_off + L1 + idx_hi] * 2.0f * th) : 0.0f;
            } else {
                float cu_lo = clamp(ul, 0.0f, 1.0f);
                float cu_hi = clamp(uh, 0.0f, 1.0f);
                float ct_lo = clamp(tl, 0.0f, 1.0f);
                float ct_hi = clamp(th, 0.0f, 1.0f);

                atomic_fetch_add_explicit(&out_w_grad[ow_base + idx_lo], d_out * (cu_lo * cu_hi), memory_order_relaxed);
                atomic_fetch_add_explicit(&out_w_grad[ow_base + H + idx_lo], d_out * (ct_lo * ct_hi), memory_order_relaxed);

                float wu = d_out * out_w[b_off + idx_lo];
                float wt = d_out * out_w[b_off + H + idx_lo];
                du_lo = (ul > 0.0f && ul < 1.0f) ? (wu * cu_hi) : 0.0f;
                du_hi = (uh > 0.0f && uh < 1.0f) ? (wu * cu_lo) : 0.0f;
                dt_lo = (tl > 0.0f && tl < 1.0f) ? (wt * ct_hi) : 0.0f;
                dt_hi = (th > 0.0f && th < 1.0f) ? (wt * ct_lo) : 0.0f;
            }

            atomic_fetch_add_explicit(&ft_bias_grad[fb_base + idx_lo], du_lo + dt_lo, memory_order_relaxed);
            atomic_fetch_add_explicit(&ft_bias_grad[fb_base + idx_hi], du_hi + dt_hi, memory_order_relaxed);

            if (idx_lo < p.thr_width) for (uint j = pieces; j < count; j++) {
                uint uf = T0 + (uint(tg_us[j]) - p.thr_base) * p.thr_width;
                uint tf = T0 + (uint(tg_them[j]) - p.thr_base) * p.thr_width;
                if (du_lo != 0.0f) atomic_fetch_add_explicit(&ft_eff_grad[uf + idx_lo], du_lo, memory_order_relaxed);
                if (dt_lo != 0.0f) atomic_fetch_add_explicit(&ft_eff_grad[tf + idx_lo], dt_lo, memory_order_relaxed);
                if (idx_hi < p.thr_width) {
                    if (du_hi != 0.0f) atomic_fetch_add_explicit(&ft_eff_grad[uf + idx_hi], du_hi, memory_order_relaxed);
                    if (dt_hi != 0.0f) atomic_fetch_add_explicit(&ft_eff_grad[tf + idx_hi], dt_hi, memory_order_relaxed);
                }
            }
            for (uint j = 0; j < pieces; j++) {
                uint uf = uint(tg_us[j]) * L1;
                uint tf = uint(tg_them[j]) * L1;
                if (du_lo != 0.0f) atomic_fetch_add_explicit(&ft_eff_grad[uf + idx_lo], du_lo, memory_order_relaxed);
                if (du_hi != 0.0f) atomic_fetch_add_explicit(&ft_eff_grad[uf + idx_hi], du_hi, memory_order_relaxed);
                if (dt_lo != 0.0f) atomic_fetch_add_explicit(&ft_eff_grad[tf + idx_lo], dt_lo, memory_order_relaxed);
                if (dt_hi != 0.0f) atomic_fetch_add_explicit(&ft_eff_grad[tf + idx_hi], dt_hi, memory_order_relaxed);
            }
        }
        if (pos + 1 < end_pos) {
            threadgroup_barrier(mem_flags::mem_threadgroup);
        }
    }
}

// AdamW step for ft_shared + ft_buckets + re-fold ft_eff + zero ft_eff_grad
kernel void adamw_ft_step(
    device float *ft_shared [[buffer(0)]],
    device float *ft_shared_m [[buffer(1)]],
    device float *ft_shared_v [[buffer(2)]],
    device float *ft_buckets [[buffer(3)]],
    device float *ft_buckets_m [[buffer(4)]],
    device float *ft_buckets_v [[buffer(5)]],
    device float *ft_eff [[buffer(6)]],
    device float *ft_eff_grad [[buffer(7)]],
    constant TrainParams &p [[buffer(8)]],
    uint gid [[thread_position_in_grid]]
) {
    uint per_bkt = p.num_features * p.l1_size;
    if (gid >= per_bkt) return;

    float lr_ft = p.lr * p.ft_lr_scale;
    float g_shared = 0.0f;
    for (uint b = 0; b < p.king_buckets; b++) {
        uint idx = b * per_bkt + gid;
        float gb = ft_eff_grad[idx];
        ft_eff_grad[idx] = 0.0f;
        g_shared += gb;

        // AdamW on ft_buckets[b]
        float w = ft_buckets[idx];
        float m = p.beta1 * ft_buckets_m[idx] + (1.0f - p.beta1) * gb;
        float v = p.beta2 * ft_buckets_v[idx] + (1.0f - p.beta2) * (gb * gb);
        ft_buckets_m[idx] = m;
        ft_buckets_v[idx] = v;
        float m_hat = m / p.bc1;
        float v_hat = v / p.bc2;
        w = w * (1.0f - lr_ft * p.bucket_decay) - lr_ft * m_hat / (sqrt(v_hat) + p.eps);
        ft_buckets[idx] = w;
    }

    // AdamW on ft_shared
    float ws = ft_shared[gid];
    float ms = p.beta1 * ft_shared_m[gid] + (1.0f - p.beta1) * g_shared;
    float vs = p.beta2 * ft_shared_v[gid] + (1.0f - p.beta2) * (g_shared * g_shared);
    ft_shared_m[gid] = ms;
    ft_shared_v[gid] = vs;
    float ms_hat = ms / p.bc1;
    float vs_hat = vs / p.bc2;
    ws = ws * (1.0f - lr_ft * p.weight_decay) - lr_ft * ms_hat / (sqrt(vs_hat) + p.eps);
    if (p.clip_limit > 0.0f) {
        ws = clamp(ws, -p.clip_limit, p.clip_limit);
    }
    ft_shared[gid] = ws;

    // Clamp ft_buckets relative to ft_shared and fold into ft_eff
    for (uint b = 0; b < p.king_buckets; b++) {
        uint idx = b * per_bkt + gid;
        float wb = ft_buckets[idx];
        if (p.clip_limit > 0.0f) {
            wb = clamp(wb, -p.clip_limit - ws, p.clip_limit - ws);
            ft_buckets[idx] = wb;
        }
        ft_eff[idx] = ws + wb;
    }
}

// AdamW step for dense params (ft_bias, out_w, out_b) with stripe reduction & zeroing
kernel void adamw_dense_step(
    device float *ft_bias [[buffer(0)]],
    device float *ft_bias_m [[buffer(1)]],
    device float *ft_bias_v [[buffer(2)]],
    device float *ft_bias_grad [[buffer(3)]],
    device float *out_w [[buffer(4)]],
    device float *out_w_m [[buffer(5)]],
    device float *out_w_v [[buffer(6)]],
    device float *out_w_grad [[buffer(7)]],
    device float *out_b [[buffer(8)]],
    device float *out_b_m [[buffer(9)]],
    device float *out_b_v [[buffer(10)]],
    device float *out_b_grad [[buffer(11)]],
    constant TrainParams &p [[buffer(12)]],
    uint gid [[thread_position_in_grid]]
) {
    uint n_fb = p.l1_size;
    uint n_ow = NUM_OUTPUT_BUCKETS * p.out_dim;
    uint n_ob = NUM_OUTPUT_BUCKETS;
    uint total = n_fb + n_ow + n_ob;
    if (gid >= total) return;

    if (gid < n_fb) {
        uint i = gid;
        float g = 0.0f;
        for (uint s = 0; s < STRIPE_COUNT; s++) {
            uint si = s * n_fb + i;
            g += ft_bias_grad[si];
            ft_bias_grad[si] = 0.0f;
        }
        float w = ft_bias[i];
        float m = p.beta1 * ft_bias_m[i] + (1.0f - p.beta1) * g;
        float v = p.beta2 * ft_bias_v[i] + (1.0f - p.beta2) * (g * g);
        ft_bias_m[i] = m;
        ft_bias_v[i] = v;
        w = w - p.lr * (m / p.bc1) / (sqrt(v / p.bc2) + p.eps);
        if (p.clip_limit > 0.0f) w = clamp(w, -p.clip_limit, p.clip_limit);
        ft_bias[i] = w;
    } else if (gid < n_fb + n_ow) {
        uint i = gid - n_fb;
        float g = 0.0f;
        for (uint s = 0; s < STRIPE_COUNT; s++) {
            uint si = s * n_ow + i;
            g += out_w_grad[si];
            out_w_grad[si] = 0.0f;
        }
        float w = out_w[i];
        float m = p.beta1 * out_w_m[i] + (1.0f - p.beta1) * g;
        float v = p.beta2 * out_w_v[i] + (1.0f - p.beta2) * (g * g);
        out_w_m[i] = m;
        out_w_v[i] = v;
        w = w - p.lr * (m / p.bc1) / (sqrt(v / p.bc2) + p.eps);
        if (p.clip_limit > 0.0f) w = clamp(w, -p.clip_limit, p.clip_limit);
        out_w[i] = w;
    } else {
        uint i = gid - n_fb - n_ow;
        float g = 0.0f;
        for (uint s = 0; s < STRIPE_COUNT; s++) {
            uint si = s * n_ob + i;
            g += out_b_grad[si];
            out_b_grad[si] = 0.0f;
        }
        float w = out_b[i];
        float m = p.beta1 * out_b_m[i] + (1.0f - p.beta1) * g;
        float v = p.beta2 * out_b_v[i] + (1.0f - p.beta2) * (g * g);
        out_b_m[i] = m;
        out_b_v[i] = v;
        w = w - p.lr * (m / p.bc1) / (sqrt(v / p.bc2) + p.eps);
        if (p.clip_limit > 0.0f) w = clamp(w, -p.clip_limit, p.clip_limit);
        out_b[i] = w;
    }
}

// AdamW step for the threat rows, which live in ft_eff after the king-bucketed piece rows
kernel void adamw_thr_step(
    device float *w_buf [[buffer(0)]],
    device float *m_buf [[buffer(1)]],
    device float *v_buf [[buffer(2)]],
    device float *g_buf [[buffer(3)]],
    constant TrainParams &p [[buffer(4)]],
    constant float &limit [[buffer(5)]],
    uint gid [[thread_position_in_grid]]
) {
    float g = g_buf[gid];
    float m = p.beta1 * m_buf[gid] + (1.0f - p.beta1) * g;
    float v = p.beta2 * v_buf[gid] + (1.0f - p.beta2) * (g * g);
    if (g != 0.0f) g_buf[gid] = 0.0f;
    m_buf[gid] = m;
    v_buf[gid] = v;
    float w = w_buf[gid];
    w = w * (1.0f - p.lr * p.weight_decay) - p.lr * (m / p.bc1) / (sqrt(v / p.bc2) + p.eps);
    w_buf[gid] = clamp(w, -limit, limit);
}
