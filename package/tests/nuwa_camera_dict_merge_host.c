/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host ASan+UBSan unit test for camera/NuwaCameraDictMerge.h (per-output merge semantics
 * for VideoOutputHandlers, VideoOutputsEnabled, and BufferPoolsByOutput, including refcount
 * leak verification and CMCapture sequential setup/teardown replay). */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "NuwaCameraDictMerge.h"

typedef enum {
    OBJ_NULL = 0,
    OBJ_SCALAR = 1,
    OBJ_BLOCK = 2,
    OBJ_DICT = 3,
} MockObjKind;

typedef struct MockObj MockObj;

typedef struct {
    char *key;
    MockObj *val;
} MockEntry;

struct MockObj {
    MockObjKind kind;
    int refcount;
    int id;
    bool immutable;
    MockEntry *entries;
    size_t count;
    size_t cap;
};

static int g_live_dicts = 0;
static int g_block_copies = 0;
static MockObj g_cf_null = { .kind = OBJ_NULL, .refcount = 1000000, .id = -1, .immutable = true };

static MockObj *mock_retain(MockObj *o) {
    if (!o) return NULL;
    if (o == &g_cf_null) return o;
    assert(o->refcount > 0);
    o->refcount++;
    return o;
}

static void mock_release(MockObj *o) {
    if (!o || o == &g_cf_null) return;
    assert(o->refcount > 0);
    o->refcount--;
    if (o->refcount == 0) {
        if (o->kind == OBJ_DICT) {
            for (size_t i = 0; i < o->count; ++i) {
                free(o->entries[i].key);
                mock_release(o->entries[i].val);
            }
            free(o->entries);
            g_live_dicts--;
            assert(g_live_dicts >= 0);
        }
        free(o);
    }
}

static MockObj *mock_make_scalar(int id) {
    MockObj *o = (MockObj *)calloc(1, sizeof(*o));
    assert(o != NULL);
    o->kind = OBJ_SCALAR;
    o->refcount = 1;
    o->id = id;
    o->immutable = true;
    return o;
}

static MockObj *mock_make_block(int id) {
    MockObj *o = (MockObj *)calloc(1, sizeof(*o));
    assert(o != NULL);
    o->kind = OBJ_BLOCK;
    o->refcount = 1;
    o->id = id;
    o->immutable = true;
    return o;
}

static MockObj *mock_dict_new(bool immutable) {
    MockObj *d = (MockObj *)calloc(1, sizeof(*d));
    assert(d != NULL);
    d->kind = OBJ_DICT;
    d->refcount = 1;
    d->immutable = immutable;
    g_live_dicts++;
    return d;
}

static MockObj *mock_dict_lookup(const MockObj *d, const char *key) {
    if (!d || d->kind != OBJ_DICT || !key) return NULL;
    for (size_t i = 0; i < d->count; ++i) {
        if (strcmp(d->entries[i].key, key) == 0) {
            return d->entries[i].val;
        }
    }
    return NULL;
}

static void mock_dict_put(MockObj *d, const char *key, MockObj *val) {
    assert(d && d->kind == OBJ_DICT && !d->immutable && key && val);
    for (size_t i = 0; i < d->count; ++i) {
        if (strcmp(d->entries[i].key, key) == 0) {
            MockObj *old = d->entries[i].val;
            d->entries[i].val = mock_retain(val);
            mock_release(old);
            return;
        }
    }
    if (d->count == d->cap) {
        size_t ncap = d->cap ? d->cap * 2u : 4u;
        MockEntry *ne = (MockEntry *)realloc(d->entries, ncap * sizeof(*ne));
        assert(ne != NULL);
        d->entries = ne;
        d->cap = ncap;
    }
    size_t klen = strlen(key);
    char *kdup = (char *)malloc(klen + 1u);
    assert(kdup != NULL);
    memcpy(kdup, key, klen + 1u);
    d->entries[d->count].key = kdup;
    d->entries[d->count].val = mock_retain(val);
    d->count++;
}

static void mock_dict_del(MockObj *d, const char *key) {
    assert(d && d->kind == OBJ_DICT && !d->immutable && key);
    for (size_t i = 0; i < d->count; ++i) {
        if (strcmp(d->entries[i].key, key) == 0) {
            free(d->entries[i].key);
            mock_release(d->entries[i].val);
            d->entries[i] = d->entries[d->count - 1u];
            d->count--;
            return;
        }
    }
}

typedef struct {
    bool copy_blocks;
} MockMergeCtx;

static NuwaDictIncomingKind op_classify_incoming(void *ctx, const void *val) {
    (void)ctx;
    if (!val) return NUWA_DICT_INCOMING_CLEAR;
    const MockObj *o = (const MockObj *)val;
    if (o->kind == OBJ_NULL) return NUWA_DICT_INCOMING_CLEAR;
    if (o->kind == OBJ_DICT) return NUWA_DICT_INCOMING_DICT;
    return NUWA_DICT_INCOMING_IGNORE;
}

static NuwaDictValKind op_classify_value(void *ctx, const void *val) {
    (void)ctx;
    if (!val) return NUWA_DICT_VAL_NULL;
    const MockObj *o = (const MockObj *)val;
    if (o->kind == OBJ_NULL) return NUWA_DICT_VAL_NULL;
    if (o->kind == OBJ_DICT) {
        return (o->count == 0u) ? NUWA_DICT_VAL_EMPTY_DICT : NUWA_DICT_VAL_DICT;
    }
    return NUWA_DICT_VAL_SCALAR;
}

static void *op_mutable_copy_or_new(void *ctx, const void *existing_dict) {
    (void)ctx;
    MockObj *mut = mock_dict_new(false);
    if (existing_dict) {
        const MockObj *ex = (const MockObj *)existing_dict;
        assert(ex->kind == OBJ_DICT);
        for (size_t i = 0; i < ex->count; ++i) {
            mock_dict_put(mut, ex->entries[i].key, ex->entries[i].val);
        }
    }
    return mut;
}

static const void *op_dict_get(void *ctx, const void *dict, const void *key) {
    (void)ctx;
    return mock_dict_lookup((const MockObj *)dict, (const char *)key);
}

static void op_dict_set(void *ctx, void *mut_dict, const void *key, const void *val) {
    MockMergeCtx *mctx = (MockMergeCtx *)ctx;
    MockObj *v = (MockObj *)val;
    if (mctx && mctx->copy_blocks && v->kind == OBJ_BLOCK) {
        g_block_copies++;
    }
    mock_dict_put((MockObj *)mut_dict, (const char *)key, v);
}

static void op_dict_remove(void *ctx, void *mut_dict, const void *key) {
    (void)ctx;
    mock_dict_del((MockObj *)mut_dict, (const char *)key);
}

static size_t op_dict_count(void *ctx, const void *dict) {
    (void)ctx;
    const MockObj *d = (const MockObj *)dict;
    return (d && d->kind == OBJ_DICT) ? d->count : 0u;
}

static void op_dict_for_each(void *ctx, const void *dict, NuwaDictIterFn fn, void *cb_ctx) {
    (void)ctx;
    const MockObj *d = (const MockObj *)dict;
    assert(d && d->kind == OBJ_DICT);
    for (size_t i = 0; i < d->count; ++i) {
        fn(d->entries[i].key, d->entries[i].val, cb_ctx);
    }
}

static const void *op_finalize_immutable(void *ctx, void *mut_dict) {
    (void)ctx;
    MockObj *mut = (MockObj *)mut_dict;
    assert(mut && mut->kind == OBJ_DICT && !mut->immutable);
    MockObj *imm = mock_dict_new(true);
    for (size_t i = 0; i < mut->count; ++i) {
        imm->immutable = false;
        mock_dict_put(imm, mut->entries[i].key, mut->entries[i].val);
        imm->immutable = true;
    }
    mock_release(mut);
    return imm;
}

static void op_release_mutable(void *ctx, void *mut_dict) {
    (void)ctx;
    mock_release((MockObj *)mut_dict);
}

static void op_release_immutable(void *ctx, const void *dict) {
    (void)ctx;
    mock_release((MockObj *)dict);
}

static NuwaDictMergeStatus merge_slot(MockObj **slot, const MockObj *incoming, bool merge_subdicts) {
    MockMergeCtx mctx = { .copy_blocks = merge_subdicts };
    const NuwaDictMergeOps ops = {
        .ctx = &mctx,
        .classify_incoming = op_classify_incoming,
        .classify_value = op_classify_value,
        .mutable_copy_or_new = op_mutable_copy_or_new,
        .dict_get = op_dict_get,
        .dict_set = op_dict_set,
        .dict_remove = op_dict_remove,
        .dict_count = op_dict_count,
        .dict_for_each = op_dict_for_each,
        .finalize_immutable = op_finalize_immutable,
        .release_mutable = op_release_mutable,
        .release_immutable = op_release_immutable,
    };
    const void *merged = NULL;
    NuwaDictMergeStatus st = nuwa_dict_merge_apply(&ops, *slot, incoming, merge_subdicts, &merged);
    if (st == NUWA_DICT_MERGE_UNCHANGED) {
        return st;
    }
    MockObj *old = *slot;
    *slot = (st == NUWA_DICT_MERGE_UPDATED) ? (MockObj *)merged : NULL;
    if (old) {
        mock_release(old);
    }
    return st;
}

static MockObj *make_single_entry_dict(const char *k, MockObj *v) {
    MockObj *d = mock_dict_new(false);
    mock_dict_put(d, k, v);
    d->immutable = true;
    return d;
}

static void test_sequential_video_output_handlers_preserves_primary_scaler(void) {
    MockObj *slot = NULL;
    MockObj *blk_pb1 = mock_make_block(101);
    MockObj *blk_db1 = mock_make_block(102);
    MockObj *blk_pb2 = mock_make_block(103);
    MockObj *blk_still = mock_make_block(104);
    MockObj *blk_meta = mock_make_block(105);

    /* 1. PrimaryScaler with PixelBufferHandler + DataBufferHandler */
    MockObj *ps_sub = mock_dict_new(false);
    mock_dict_put(ps_sub, "PixelBufferHandler", blk_pb1);
    mock_dict_put(ps_sub, "DataBufferHandler", blk_db1);
    ps_sub->immutable = true;
    MockObj *in1 = make_single_entry_dict("PrimaryScaler", ps_sub);
    assert(merge_slot(&slot, in1, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in1);
    mock_release(ps_sub);

    /* 2. SecondaryScaler with PixelBufferHandler + DataBufferHandler=kCFNull */
    MockObj *ss_sub = mock_dict_new(false);
    mock_dict_put(ss_sub, "PixelBufferHandler", blk_pb2);
    mock_dict_put(ss_sub, "DataBufferHandler", &g_cf_null);
    ss_sub->immutable = true;
    MockObj *in2 = make_single_entry_dict("SecondaryScaler", ss_sub);
    assert(merge_slot(&slot, in2, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in2);
    mock_release(ss_sub);

    /* 3. IntermediateTap with all kCFNull handlers -> must not be inserted */
    MockObj *it_sub = mock_dict_new(false);
    mock_dict_put(it_sub, "PixelBufferHandler", &g_cf_null);
    mock_dict_put(it_sub, "DataBufferHandler", &g_cf_null);
    it_sub->immutable = true;
    MockObj *in3 = make_single_entry_dict("IntermediateTap", it_sub);
    assert(merge_slot(&slot, in3, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in3);
    mock_release(it_sub);

    /* 4. StillImage active */
    MockObj *st_sub = make_single_entry_dict("PixelBufferHandler", blk_still);
    MockObj *in4 = make_single_entry_dict("StillImage", st_sub);
    assert(merge_slot(&slot, in4, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in4);
    mock_release(st_sub);

    /* 5..9. Remaining outputs from CMCapture sequence (empty/null) */
    MockObj *empty_sub = mock_dict_new(true);
    MockObj *in5 = make_single_entry_dict("StillImageIntermediateTap", empty_sub);
    assert(merge_slot(&slot, in5, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in5);
    mock_release(empty_sub);

    const char *null_outs[] = { "StillImageQuadra", "StillImageRaw", "Depth", "PointCloud" };
    for (size_t i = 0; i < sizeof(null_outs) / sizeof(null_outs[0]); ++i) {
        MockObj *in_n = make_single_entry_dict(null_outs[i], &g_cf_null);
        assert(merge_slot(&slot, in_n, true) == NUWA_DICT_MERGE_UPDATED);
        mock_release(in_n);
    }

    /* 10. Metadata (final call in CMCapture loop that previously wiped PrimaryScaler!) */
    MockObj *meta_sub = make_single_entry_dict("DataBufferHandler", blk_meta);
    MockObj *in10 = make_single_entry_dict("Metadata", meta_sub);
    assert(merge_slot(&slot, in10, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in10);
    mock_release(meta_sub);

    /* Verify PrimaryScaler and all active outputs survived intact */
    assert(slot != NULL && slot->count == 4u);
    MockObj *got_ps = mock_dict_lookup(slot, "PrimaryScaler");
    assert(got_ps && got_ps->kind == OBJ_DICT && got_ps->count == 2u);
    assert(mock_dict_lookup(got_ps, "PixelBufferHandler") == blk_pb1);
    assert(mock_dict_lookup(got_ps, "DataBufferHandler") == blk_db1);

    MockObj *got_ss = mock_dict_lookup(slot, "SecondaryScaler");
    assert(got_ss && got_ss->kind == OBJ_DICT && got_ss->count == 1u);
    assert(mock_dict_lookup(got_ss, "PixelBufferHandler") == blk_pb2);
    assert(mock_dict_lookup(got_ss, "DataBufferHandler") == NULL);

    MockObj *got_still = mock_dict_lookup(slot, "StillImage");
    assert(got_still && mock_dict_lookup(got_still, "PixelBufferHandler") == blk_still);

    MockObj *got_meta = mock_dict_lookup(slot, "Metadata");
    assert(got_meta && mock_dict_lookup(got_meta, "DataBufferHandler") == blk_meta);

    assert(mock_dict_lookup(slot, "IntermediateTap") == NULL);
    assert(mock_dict_lookup(slot, "StillImageIntermediateTap") == NULL);
    assert(mock_dict_lookup(slot, "StillImageQuadra") == NULL);
    assert(mock_dict_lookup(slot, "Depth") == NULL);
    assert(mock_dict_lookup(slot, "PointCloud") == NULL);
    assert(g_block_copies >= 5);

    mock_release(slot);
    assert(blk_pb1->refcount == 1);
    assert(blk_db1->refcount == 1);
    assert(blk_pb2->refcount == 1);
    assert(blk_still->refcount == 1);
    assert(blk_meta->refcount == 1);
    mock_release(blk_pb1);
    mock_release(blk_db1);
    mock_release(blk_pb2);
    mock_release(blk_still);
    mock_release(blk_meta);
}

static void test_subdict_update_and_teardown(void) {
    MockObj *slot = NULL;
    MockObj *blk_pb1 = mock_make_block(201);
    MockObj *blk_db1 = mock_make_block(202);
    MockObj *blk_pb2 = mock_make_block(203);
    MockObj *blk_pb3 = mock_make_block(204);

    /* Initial PrimaryScaler + SecondaryScaler */
    MockObj *ps = mock_dict_new(false);
    mock_dict_put(ps, "PixelBufferHandler", blk_pb1);
    mock_dict_put(ps, "DataBufferHandler", blk_db1);
    ps->immutable = true;
    MockObj *in1 = make_single_entry_dict("PrimaryScaler", ps);
    assert(merge_slot(&slot, in1, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in1);
    mock_release(ps);

    MockObj *ss = make_single_entry_dict("PixelBufferHandler", blk_pb2);
    MockObj *in2 = make_single_entry_dict("SecondaryScaler", ss);
    assert(merge_slot(&slot, in2, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in2);
    mock_release(ss);

    /* Update only PrimaryScaler.PixelBufferHandler -> DataBufferHandler & SecondaryScaler stay */
    MockObj *ps_upd = make_single_entry_dict("PixelBufferHandler", blk_pb3);
    MockObj *in3 = make_single_entry_dict("PrimaryScaler", ps_upd);
    assert(merge_slot(&slot, in3, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in3);
    mock_release(ps_upd);

    assert(blk_pb1->refcount == 1); /* old block released */
    MockObj *got_ps = mock_dict_lookup(slot, "PrimaryScaler");
    assert(got_ps && got_ps->count == 2u);
    assert(mock_dict_lookup(got_ps, "PixelBufferHandler") == blk_pb3);
    assert(mock_dict_lookup(got_ps, "DataBufferHandler") == blk_db1);

    /* Clear only PrimaryScaler.DataBufferHandler via kCFNull */
    MockObj *ps_clr_db = make_single_entry_dict("DataBufferHandler", &g_cf_null);
    MockObj *in4 = make_single_entry_dict("PrimaryScaler", ps_clr_db);
    assert(merge_slot(&slot, in4, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in4);
    mock_release(ps_clr_db);

    assert(blk_db1->refcount == 1);
    got_ps = mock_dict_lookup(slot, "PrimaryScaler");
    assert(got_ps && got_ps->count == 1u);
    assert(mock_dict_lookup(got_ps, "PixelBufferHandler") == blk_pb3);
    assert(mock_dict_lookup(got_ps, "DataBufferHandler") == NULL);

    /* CMCapture teardown of PrimaryScaler: both keys set to kCFNull -> PrimaryScaler removed */
    MockObj *ps_td = mock_dict_new(false);
    mock_dict_put(ps_td, "PixelBufferHandler", &g_cf_null);
    mock_dict_put(ps_td, "DataBufferHandler", &g_cf_null);
    ps_td->immutable = true;
    MockObj *in5 = make_single_entry_dict("PrimaryScaler", ps_td);
    assert(merge_slot(&slot, in5, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in5);
    mock_release(ps_td);

    assert(blk_pb3->refcount == 1);
    assert(slot != NULL && slot->count == 1u);
    assert(mock_dict_lookup(slot, "PrimaryScaler") == NULL);
    assert(mock_dict_lookup(slot, "SecondaryScaler") != NULL);

    /* Teardown final output SecondaryScaler -> slot transitions to CLEARED (NULL) */
    MockObj *ss_td = make_single_entry_dict("PixelBufferHandler", &g_cf_null);
    MockObj *in6 = make_single_entry_dict("SecondaryScaler", ss_td);
    assert(merge_slot(&slot, in6, true) == NUWA_DICT_MERGE_CLEARED);
    mock_release(in6);
    mock_release(ss_td);

    assert(slot == NULL);
    assert(blk_pb2->refcount == 1);
    mock_release(blk_pb1);
    mock_release(blk_db1);
    mock_release(blk_pb2);
    mock_release(blk_pb3);
}

static void test_video_outputs_enabled_merge_and_disable(void) {
    MockObj *slot = NULL;
    MockObj *v_true = mock_make_scalar(1);
    MockObj *v_false = mock_make_scalar(0);

    MockObj *in1 = make_single_entry_dict("PrimaryScaler", v_true);
    assert(merge_slot(&slot, in1, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in1);

    MockObj *in2 = make_single_entry_dict("SecondaryScaler", v_true);
    assert(merge_slot(&slot, in2, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in2);

    MockObj *in3 = make_single_entry_dict("Metadata", v_false);
    assert(merge_slot(&slot, in3, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in3);

    assert(slot && slot->count == 3u);
    assert(mock_dict_lookup(slot, "PrimaryScaler") == v_true);
    assert(mock_dict_lookup(slot, "SecondaryScaler") == v_true);
    assert(mock_dict_lookup(slot, "Metadata") == v_false);

    /* Explicit false must remain stored (so enabled.count > 0 blocks delivery for disabled output) */
    MockObj *in4 = make_single_entry_dict("PrimaryScaler", v_false);
    assert(merge_slot(&slot, in4, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in4);
    assert(slot && slot->count == 3u);
    assert(mock_dict_lookup(slot, "PrimaryScaler") == v_false);
    assert(mock_dict_lookup(slot, "SecondaryScaler") == v_true);

    /* Removing one output via kCFNull keeps the others */
    MockObj *in5 = make_single_entry_dict("Metadata", &g_cf_null);
    assert(merge_slot(&slot, in5, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in5);
    assert(slot && slot->count == 2u);
    assert(mock_dict_lookup(slot, "Metadata") == NULL);
    assert(mock_dict_lookup(slot, "PrimaryScaler") == v_false);
    assert(mock_dict_lookup(slot, "SecondaryScaler") == v_true);

    mock_release(slot);
    assert(v_true->refcount == 1 && v_false->refcount == 1);
    mock_release(v_true);
    mock_release(v_false);
}

static void test_buffer_pools_by_output_merge_and_remove(void) {
    MockObj *slot = NULL;
    MockObj *pool1 = mock_make_scalar(301);
    MockObj *pool2 = mock_make_scalar(302);
    MockObj *pool2_new = mock_make_scalar(303);
    MockObj *pool3 = mock_make_scalar(304);
    int copies_before = g_block_copies;

    MockObj *in1 = make_single_entry_dict("PrimaryScaler", pool1);
    assert(merge_slot(&slot, in1, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in1);

    MockObj *in2 = make_single_entry_dict("SecondaryScaler", pool2);
    assert(merge_slot(&slot, in2, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in2);

    MockObj *in3 = make_single_entry_dict("StillImage", pool3);
    assert(merge_slot(&slot, in3, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in3);

    /* Replace SecondaryScaler pool without losing PrimaryScaler or StillImage */
    MockObj *in4 = make_single_entry_dict("SecondaryScaler", pool2_new);
    assert(merge_slot(&slot, in4, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in4);
    assert(pool2->refcount == 1);
    assert(slot && slot->count == 3u);
    assert(mock_dict_lookup(slot, "PrimaryScaler") == pool1);
    assert(mock_dict_lookup(slot, "SecondaryScaler") == pool2_new);
    assert(mock_dict_lookup(slot, "StillImage") == pool3);

    /* Remove SecondaryScaler via kCFNull and StillImage via empty dict -> PrimaryScaler remains */
    MockObj *in5 = make_single_entry_dict("SecondaryScaler", &g_cf_null);
    assert(merge_slot(&slot, in5, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in5);

    MockObj *empty = mock_dict_new(true);
    MockObj *in6 = make_single_entry_dict("StillImage", empty);
    assert(merge_slot(&slot, in6, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in6);
    mock_release(empty);

    assert(slot && slot->count == 1u);
    assert(mock_dict_lookup(slot, "PrimaryScaler") == pool1);
    assert(pool2_new->refcount == 1 && pool3->refcount == 1);

    /* Remove final pool -> CLEARED */
    MockObj *in7 = make_single_entry_dict("PrimaryScaler", &g_cf_null);
    assert(merge_slot(&slot, in7, false) == NUWA_DICT_MERGE_CLEARED);
    mock_release(in7);
    assert(slot == NULL);
    assert(g_block_copies == copies_before); /* never block-copy pools */
    assert(pool1->refcount == 1);

    mock_release(pool1);
    mock_release(pool2);
    mock_release(pool2_new);
    mock_release(pool3);
}

static void test_edge_cases_empty_null_nondict_and_aliasing(void) {
    MockObj *slot = NULL;
    MockObj *pool1 = mock_make_scalar(401);
    MockObj *bogus = mock_make_scalar(402);
    MockObj *empty = mock_dict_new(true);

    /* Empty dict on NULL slot -> UNCHANGED, stays NULL */
    assert(merge_slot(&slot, empty, true) == NUWA_DICT_MERGE_UNCHANGED);
    assert(slot == NULL);

    /* Populate PrimaryScaler */
    MockObj *in1 = make_single_entry_dict("PrimaryScaler", pool1);
    assert(merge_slot(&slot, in1, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in1);

    /* Empty incoming dict on populated slot -> UNCHANGED (Apple H13ISP no-op semantics) */
    MockObj *before = slot;
    assert(merge_slot(&slot, empty, false) == NUWA_DICT_MERGE_UNCHANGED);
    assert(slot == before && mock_dict_lookup(slot, "PrimaryScaler") == pool1);

    /* Non-dictionary incoming value -> UNCHANGED (defensive ignore) */
    assert(merge_slot(&slot, bogus, false) == NUWA_DICT_MERGE_UNCHANGED);
    assert(slot == before && mock_dict_lookup(slot, "PrimaryScaler") == pool1);

    /* Self-aliasing incoming == existing -> safely rebuilt without UAF */
    assert(merge_slot(&slot, slot, false) == NUWA_DICT_MERGE_UPDATED);
    assert(slot != NULL && mock_dict_lookup(slot, "PrimaryScaler") == pool1);

    /* kCFNull clears entire slot */
    assert(merge_slot(&slot, &g_cf_null, false) == NUWA_DICT_MERGE_CLEARED);
    assert(slot == NULL && pool1->refcount == 1);

    /* Re-populate and test NULL clears entire slot */
    MockObj *in2 = make_single_entry_dict("PrimaryScaler", pool1);
    assert(merge_slot(&slot, in2, false) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in2);
    assert(merge_slot(&slot, NULL, false) == NUWA_DICT_MERGE_CLEARED);
    assert(slot == NULL && pool1->refcount == 1);

    /* Defensive: existing non-dict value overwritten by sub-dict when merge_subdicts=true */
    MockObj *in3 = make_single_entry_dict("PrimaryScaler", bogus);
    assert(merge_slot(&slot, in3, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in3);
    MockObj *blk = mock_make_block(403);
    MockObj *sub = make_single_entry_dict("PixelBufferHandler", blk);
    MockObj *in4 = make_single_entry_dict("PrimaryScaler", sub);
    assert(merge_slot(&slot, in4, true) == NUWA_DICT_MERGE_UPDATED);
    mock_release(in4);
    mock_release(sub);
    MockObj *got = mock_dict_lookup(slot, "PrimaryScaler");
    assert(got && got->kind == OBJ_DICT && mock_dict_lookup(got, "PixelBufferHandler") == blk);

    mock_release(slot);
    assert(blk->refcount == 1 && bogus->refcount == 1);
    mock_release(blk);
    mock_release(pool1);
    mock_release(bogus);
    mock_release(empty);
}

int main(void) {
    test_sequential_video_output_handlers_preserves_primary_scaler();
    test_subdict_update_and_teardown();
    test_video_outputs_enabled_merge_and_disable();
    test_buffer_pools_by_output_merge_and_remove();
    test_edge_cases_empty_null_nondict_and_aliasing();
    assert(g_live_dicts == 0);
    printf("PASS: nuwa_camera_dict_merge_host (all 5 suites, 0 leaked dicts)\n");
    return 0;
}
