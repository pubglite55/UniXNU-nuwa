// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Count only table-key inspections. The governor replay separately uses the real Levels.
#include <initializer_list>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(2); } } while (0)

struct Keys {
    uint32_t values[40];
    unsigned length;
    mutable unsigned reads;
    uint32_t operator[](unsigned i) const {
        CHECK(i < length);
        ++reads;
        return values[i];
    }
};
struct Levels { unsigned count; Keys khz; };
#include "lookup.inc"

struct Counts {
    unsigned calls, oldReads, newReads, more;
    void add(unsigned before, unsigned after) {
        ++calls;
        oldReads += before;
        newReads += after;
        more += after > before;
    }
    void report(const char *name) const {
        printf("%s: %u calls, keys %u -> %u, more keys on %u calls\n", name, calls, oldReads, newReads, more);
    }
};

static Counts ranks, all, low;
static unsigned worstOld, worstNew, checked;
static void compare(const Levels &l, uint64_t need, Counts *group = nullptr, bool light = false) {
    l.khz.reads = 0;
    const unsigned expected = linear(l, need), before = l.khz.reads;
    l.khz.reads = 0;
    const unsigned actual = demandLevel(l, need), after = l.khz.reads;
    CHECK(expected == actual && actual < l.count);
    unsigned bound = l.count > 1 ? 1 : 0;
    for (unsigned n = l.count - 1; n > 1; n = (n + 1) / 2) ++bound;
    CHECK(after <= bound && (actual || after == before));
    if (before > worstOld) worstOld = before;
    if (after > worstNew) worstNew = after;
    if (group) group->add(before, after);
    if (light) low.add(before, after);
    ++checked;
}

int main() {
    for (unsigned n = 1; n <= 40; ++n) {
        Levels l{};
        l.count = l.khz.length = n;
        for (unsigned i = 0; i < n; ++i) l.khz.values[i] = (16 + 4 * i) * 19200u;
        for (unsigned i = 0; i < n; ++i) compare(l, l.khz.values[i], &ranks);
        compare(l, UINT64_MAX, &ranks);
        // Equal weight per length. Hold first, middle and top as the previous
        // vote and sweep every proportional-demand load; light is 0..199/1000.
        const unsigned slots[] = {0, n / 2, n - 1};
        for (unsigned at : slots) {
            for (unsigned busy = 0; busy < 850; ++busy) {
                const uint64_t need = uint64_t(l.khz.values[at]) * busy * 125 / 100000;
                compare(l, need, &all, busy < 200);
            }
        }
        // Stable sort can put previously nonadjacent equal rows together.
        for (unsigned i = 0; i < n; ++i) l.khz.values[i] = i == n - 1 ? UINT32_MAX : (i / 3) * 19200u;
        for (unsigned i = 0; i < n; ++i) {
            const uint64_t v = l.khz.values[i];
            if (v) compare(l, v - 1);
            compare(l, v);
            compare(l, v + 1);
        }
        compare(l, UINT64_MAX);
    }
    // Empty table: no key exists and neither implementation may inspect storage.
    {
        Levels l{};
        for (uint64_t need : {0ull, 1ull, UINT64_MAX}) {
            l.khz.reads = 0;
            CHECK(demandLevel(l, need) == 0 && l.khz.reads == 0);
            l.khz.reads = 0;
            CHECK(linear(l, need) == 0 && l.khz.reads == 0);
        }
    }
    // Repeated frequencies keep the first equal row; demand above the ceiling takes the last row.
    {
        Levels l{};
        l.count = l.khz.length = 6;
        const uint32_t keys[6] = {100, 100, 200, 200, 300, 300};
        for (unsigned i = 0; i < 6; ++i) l.khz.values[i] = keys[i];
        for (uint64_t need : {0ull, 99ull, 100ull, 101ull, 199ull, 200ull, 201ull, 300ull, 301ull, UINT64_MAX})
            compare(l, need);
        CHECK(demandLevel(l, 100) == 0 && demandLevel(l, 200) == 2 && demandLevel(l, 300) == 4);
        CHECK(demandLevel(l, 0) == 0 && demandLevel(l, UINT64_MAX) == 5);
    }
    // Turbo lives outside Levels::khz: even an enormous demand stays on the last non-turbo row.
    {
        Levels l{};
        l.count = l.khz.length = 3;
        l.khz.values[0] = 100; l.khz.values[1] = 200; l.khz.values[2] = 300;
        CHECK(demandLevel(l, 0) == 0 && demandLevel(l, 300) == 2 && demandLevel(l, UINT64_MAX) == 2);
    }
    // Governor demand arithmetic across the 499/500 and 849/850 busy boundaries.
    {
        Levels l{};
        l.count = l.khz.length = 40;
        for (unsigned i = 0; i < 40; ++i) l.khz.values[i] = (16 + 4 * i) * 19200u;
        for (uint32_t curKHz : {l.khz.values[0], l.khz.values[19], l.khz.values[39]})
            for (unsigned busy = 0; busy <= 1000; ++busy)
                compare(l, (uint64_t)curKHz * busy * 125 / 100000);
    }
    CHECK(worstOld == 39 && worstNew <= 7 && all.newReads < all.oldReads);
    printf("%u differential lookups, worst keys %u -> %u\n", checked, worstOld, worstNew);
    ranks.report("one per rank including above maximum");
    all.report("equal lengths, busy 0..849");
    low.report("equal lengths, busy 0..199");
}
