// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Pure-C per-output dictionary merge policy for the Nuwa Camera Phase 1 HAL
// (VideoOutputHandlers, VideoOutputsEnabled, BufferPoolsByOutput).
//
// Shared by camera/NuwaIspCapture.m (via CoreFoundation callbacks) and host
// unit tests (package/tests/nuwa_camera_dict_merge_host.c) so every sequential
// per-output merge, sub-dictionary handler merge, kCFNull/empty-dict removal,
// empty-incoming no-op, and full clear rule is verified on the host without an
// iOS SDK.
#ifndef NUWA_CAMERA_DICT_MERGE_H
#define NUWA_CAMERA_DICT_MERGE_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    NUWA_DICT_INCOMING_CLEAR = 0,  /* NULL or kCFNull: clear entire slot */
    NUWA_DICT_INCOMING_IGNORE = 1, /* non-dictionary: leave existing slot untouched */
    NUWA_DICT_INCOMING_DICT = 2,   /* dictionary: merge entries per outputID */
} NuwaDictIncomingKind;

typedef enum {
    NUWA_DICT_VAL_NULL = 0,       /* NULL or kCFNull: remove key */
    NUWA_DICT_VAL_EMPTY_DICT = 1, /* empty sub-dictionary @{}: remove key */
    NUWA_DICT_VAL_DICT = 2,       /* non-empty sub-dictionary */
    NUWA_DICT_VAL_SCALAR = 3,     /* any other value (NSNumber, block, CVPixelBufferPool, ...) */
} NuwaDictValKind;

typedef enum {
    NUWA_DICT_MERGE_UNCHANGED = 0, /* keep existing slot unchanged (non-dict or empty incoming dict) */
    NUWA_DICT_MERGE_CLEARED = 1,   /* clear slot to NULL (incoming NULL/kCFNull or all keys removed) */
    NUWA_DICT_MERGE_UPDATED = 2,   /* *out_dict receives newly owned immutable dictionary */
} NuwaDictMergeStatus;

typedef void (*NuwaDictIterFn)(const void *key, const void *val, void *cb_ctx);

typedef struct {
    void *ctx;
    NuwaDictIncomingKind (*classify_incoming)(void *ctx, const void *val);
    NuwaDictValKind (*classify_value)(void *ctx, const void *val);
    void *(*mutable_copy_or_new)(void *ctx, const void *existing_dict);
    const void *(*dict_get)(void *ctx, const void *dict, const void *key);
    void (*dict_set)(void *ctx, void *mut_dict, const void *key, const void *val);
    void (*dict_remove)(void *ctx, void *mut_dict, const void *key);
    size_t (*dict_count)(void *ctx, const void *dict);
    void (*dict_for_each)(void *ctx, const void *dict, NuwaDictIterFn fn, void *cb_ctx);
    const void *(*finalize_immutable)(void *ctx, void *mut_dict);
    void (*release_mutable)(void *ctx, void *mut_dict);
    void (*release_immutable)(void *ctx, const void *dict);
} NuwaDictMergeOps;

typedef struct {
    const NuwaDictMergeOps *ops;
    void *mut_dict;
    bool merge_subdicts;
} NuwaDictMergeIterCtx;

static inline void nuwa_dict_merge_sub_cb(const void *sub_key, const void *sub_val, void *raw_ctx) {
    NuwaDictMergeIterCtx *ictx = (NuwaDictMergeIterCtx *)raw_ctx;
    const NuwaDictMergeOps *ops = ictx->ops;
    NuwaDictValKind vk = ops->classify_value(ops->ctx, sub_val);
    if (vk == NUWA_DICT_VAL_NULL || vk == NUWA_DICT_VAL_EMPTY_DICT) {
        ops->dict_remove(ops->ctx, ictx->mut_dict, sub_key);
    } else {
        ops->dict_set(ops->ctx, ictx->mut_dict, sub_key, sub_val);
    }
}

static inline void nuwa_dict_merge_top_cb(const void *key, const void *val, void *raw_ctx) {
    NuwaDictMergeIterCtx *ictx = (NuwaDictMergeIterCtx *)raw_ctx;
    const NuwaDictMergeOps *ops = ictx->ops;
    NuwaDictValKind vk = ops->classify_value(ops->ctx, val);
    if (vk == NUWA_DICT_VAL_NULL || vk == NUWA_DICT_VAL_EMPTY_DICT) {
        ops->dict_remove(ops->ctx, ictx->mut_dict, key);
        return;
    }
    if (ictx->merge_subdicts && vk == NUWA_DICT_VAL_DICT) {
        const void *old_sub = ops->dict_get(ops->ctx, ictx->mut_dict, key);
        if (old_sub && ops->classify_value(ops->ctx, old_sub) != NUWA_DICT_VAL_DICT) {
            old_sub = NULL;
        }
        void *sub_mut = ops->mutable_copy_or_new(ops->ctx, old_sub);
        if (!sub_mut) {
            return;
        }
        NuwaDictMergeIterCtx sub_ctx = {
            .ops = ops,
            .mut_dict = sub_mut,
            .merge_subdicts = false,
        };
        ops->dict_for_each(ops->ctx, val, nuwa_dict_merge_sub_cb, &sub_ctx);
        if (ops->dict_count(ops->ctx, sub_mut) == 0u) {
            ops->release_mutable(ops->ctx, sub_mut);
            ops->dict_remove(ops->ctx, ictx->mut_dict, key);
        } else {
            const void *sub_imm = ops->finalize_immutable(ops->ctx, sub_mut);
            if (sub_imm) {
                ops->dict_set(ops->ctx, ictx->mut_dict, key, sub_imm);
                ops->release_immutable(ops->ctx, sub_imm);
            }
        }
        return;
    }
    ops->dict_set(ops->ctx, ictx->mut_dict, key, val);
}

static inline NuwaDictMergeStatus nuwa_dict_merge_apply(const NuwaDictMergeOps *ops,
                                                        const void *existing,
                                                        const void *incoming,
                                                        bool merge_subdicts,
                                                        const void **out_dict) {
    if (!ops || !out_dict) {
        return NUWA_DICT_MERGE_UNCHANGED;
    }
    *out_dict = NULL;

    NuwaDictIncomingKind ik = ops->classify_incoming(ops->ctx, incoming);
    if (ik == NUWA_DICT_INCOMING_CLEAR) {
        return NUWA_DICT_MERGE_CLEARED;
    }
    if (ik != NUWA_DICT_INCOMING_DICT) {
        return NUWA_DICT_MERGE_UNCHANGED;
    }
    /* Empty incoming dictionary updates zero keys -> no-op, matching Apple H13ISP
     * SetVideoOutputHandlers / SetVideoOutputsEnabled semantics (teardown clears
     * outputs explicitly by passing kCFNull entries per outputID). */
    if (ops->dict_count(ops->ctx, incoming) == 0u) {
        return NUWA_DICT_MERGE_UNCHANGED;
    }

    void *mut = ops->mutable_copy_or_new(ops->ctx, existing);
    if (!mut) {
        return NUWA_DICT_MERGE_UNCHANGED;
    }
    NuwaDictMergeIterCtx top_ctx = {
        .ops = ops,
        .mut_dict = mut,
        .merge_subdicts = merge_subdicts,
    };
    ops->dict_for_each(ops->ctx, incoming, nuwa_dict_merge_top_cb, &top_ctx);
    if (ops->dict_count(ops->ctx, mut) == 0u) {
        ops->release_mutable(ops->ctx, mut);
        return NUWA_DICT_MERGE_CLEARED;
    }
    const void *imm = ops->finalize_immutable(ops->ctx, mut);
    if (!imm) {
        return NUWA_DICT_MERGE_UNCHANGED;
    }
    *out_dict = imm;
    return NUWA_DICT_MERGE_UPDATED;
}

#endif /* NUWA_CAMERA_DICT_MERGE_H */
