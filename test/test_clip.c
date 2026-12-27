#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clip.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); exit(1); } } while (0)

static clip_store_t s, before;

// The lock: never nested, and every block linked under it was filled before.
static unsigned locks;
static bool locked;
static void check_links(void);
uint32_t clip_lock(void) { CHECK(!locked); locked = true; locks++; return 7; }
void clip_unlock(uint32_t state) { CHECK(locked && state == 7); locked = false; check_links(); }

static uint8_t seen[POOL_BLOCKS];
static unsigned reach(uint16_t root) {
    if (root == BLOCK_NONE) return 0;
    unsigned n = 1;
    uint16_t block = root & 0x7FFF;
    CHECK(block < POOL_BLOCKS && !seen[block]);
    seen[block] = 1;
    if (!(root & ROOT_TABLE)) return 1;
    for (unsigned b = 0; b < CLIP_BARS; b++) {
        uint16_t bar = s.pool[block].bar[b];
        if (bar == BLOCK_NONE) continue;
        CHECK(bar < POOL_BLOCKS && !seen[bar]);
        seen[bar] = 1;
        n++;
    }
    return n;
}
// No block is reachable twice. Returns the blocks reachable.
static unsigned reachable(void) {
    memset(seen, 0, sizeof(seen));
    unsigned n = 0;
    for (unsigned l = 0; l < MAX_PATTERNS; l++) {
        for (unsigned t = 0; t < NUM_TRACKS; t++) n += reach(s.clips[l][t].root);
        for (unsigned t = 0; t < KIT_TRACK_SLOTS; t++) n += reach(s.kit_root[l][t]);
    }
    return n;
}
static bool deep_checks;
static void check_links(void) { if (deep_checks) reachable(); }

// Every block is reachable or free; a stored bar is never empty; a table always
// has a bar past bar 0.
static void check_store(void) {
    unsigned used = reachable(), free_blocks = 0;
    for (uint16_t b = s.free_head; b != BLOCK_NONE; b = s.pool[b].next_free) {
        CHECK(b < POOL_BLOCKS && !seen[b]);
        seen[b] = 1;
        free_blocks++;
    }
    CHECK(free_blocks == s.free_count && used + free_blocks == POOL_BLOCKS);
    for (uint8_t l = 0; l < MAX_PATTERNS; l++) {
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            for (int layer = 0; layer < (t < KIT_TRACK_SLOTS ? 2 : 1); layer++) {
                uint32_t mask = clip_bar_mask(&s, l, t, (clip_layer_t)layer);
                uint16_t root = layer ? s.kit_root[l][t] : s.clips[l][t].root;
                CHECK((mask >> 1 != 0) == (root != BLOCK_NONE && (root & ROOT_TABLE)));
                for (uint8_t b = 0; mask >> b; b++) {
                    static const uint32_t zero[16];
                    const void *bar = layer ? (const void *)clip_bar_kit(&s, l, t, b)
                                            : (const void *)clip_bar_steps(&s, l, t, b);
                    CHECK((memcmp(bar, zero, 64) != 0) == ((mask >> b) & 1));
                    if (b == 31) break;
                }
            }
        }
    }
}

static step_t note(uint8_t n) { return (step_t){n, 100, STEP_FLAG_ACTIVE, 0}; }
static bool same(step_t a, step_t b) { return memcmp(&a, &b, sizeof(a)) == 0; }
static unsigned used(void) { return POOL_BLOCKS - clip_pool_free(&s); }

static void sizes(void) {
    CHECK(sizeof(step_t) == 4 && sizeof(block_t) == 64 && sizeof(clip_t) == 8);
    if (sizeof(track_type_t) == 1) {        // as on the RP2040
        CHECK(sizeof(location_t) == 458);
        CHECK(sizeof(clip_store_t) == 162628);
    }
}

static void fresh_store_is_empty(void) {
    CHECK(clip_pool_free(&s) == 2048);
    for (uint8_t l = 0; l < MAX_PATTERNS; l++) {
        const clip_t *c = &s.clips[l][63];
        CHECK(c->root == BLOCK_NONE && c->length == 16 && c->end == CLIP_END_LOOP && c->plays == 1);
        CHECK(c->target == (l + 1) % 32);
        CHECK(!clip_has_notes(&s, l, 63) && s.kit_root[l][7] == BLOCK_NONE);
    }
    CHECK(same(clip_get_step(&s, 0, 0, 511), (step_t){0}));
    CHECK(same(clip_get_step(&s, 0, 0, 512), (step_t){0}));
    CHECK(clip_get_kit(&s, 0, 8, 0) == 0);          // no kit layer past track 8
    CHECK(!clip_set_kit(&s, 0, 8, 0, 4) && !clip_set_step(&s, 0, 0, 512, note(1)));
    CHECK(!clip_set_step(&s, 32, 0, 0, note(1)) && !clip_set_step(&s, 0, 64, 0, note(1)));
    CHECK(used() == 0);
}

static void first_note_allocates_bar0_root(void) {
    CHECK(clip_set_step(&s, 3, 9, 5, note(60)));
    CHECK(used() == 1 && !(s.clips[3][9].root & ROOT_TABLE));
    CHECK(same(clip_get_step(&s, 3, 9, 5), note(60)) && clip_has_notes(&s, 3, 9));
    CHECK(clip_set_step(&s, 3, 9, 6, (step_t){0}));  // nothing to store
    CHECK(clip_set_step(&s, 3, 10, 6, (step_t){0}) && used() == 1);
}

static void note_in_bar3_promotes_to_table(void) {
    CHECK(clip_set_step(&s, 0, 0, 2, note(40)));
    uint16_t bar0 = s.clips[0][0].root;
    CHECK(clip_set_step(&s, 0, 0, 3 * 16 + 1, note(41)));
    CHECK(used() == 3 && (s.clips[0][0].root & ROOT_TABLE));
    CHECK(s.pool[s.clips[0][0].root & 0x7FFF].bar[0] == bar0);
    CHECK(same(clip_get_step(&s, 0, 0, 2), note(40)) && same(clip_get_step(&s, 0, 0, 49), note(41)));
    CHECK(clip_bar_mask(&s, 0, 0, CLIP_NOTES) == 0x9);
    CHECK(clip_set_step(&s, 1, 0, 100, note(42)));   // with no bar 0
    CHECK(used() == 5 && clip_bar_mask(&s, 1, 0, CLIP_NOTES) == 1u << 6);
}

static void zeroing_a_bar_frees_it(void) {
    CHECK(clip_set_step(&s, 0, 0, 2, note(40)) && clip_set_step(&s, 0, 0, 3, note(41)));
    CHECK(clip_set_step(&s, 0, 0, 2, (step_t){0}) && used() == 1);
    CHECK(clip_set_step(&s, 0, 0, 3, (step_t){0}) && used() == 0);
    CHECK(s.clips[0][0].root == BLOCK_NONE);
}

static void table_demotes_when_only_bar0_left(void) {
    CHECK(clip_set_step(&s, 0, 0, 0, note(40)) && clip_set_step(&s, 0, 0, 511, note(41)));
    CHECK(clip_set_step(&s, 0, 0, 511, (step_t){0}));
    CHECK(used() == 1 && !(s.clips[0][0].root & ROOT_TABLE));
    CHECK(same(clip_get_step(&s, 0, 0, 0), note(40)));
}

static void kit_layer_independent(void) {
    CHECK(clip_set_step(&s, 0, 1, 4, note(40)) && clip_set_kit(&s, 0, 1, 4, 0x55u | 9u << 24));
    CHECK(used() == 2 && clip_get_kit(&s, 0, 1, 4) == (0x55u | 9u << 24));
    CHECK(clip_set_step(&s, 0, 1, 4, (step_t){0}));
    CHECK(used() == 1 && clip_get_kit(&s, 0, 1, 4) == (0x55u | 9u << 24));
    CHECK(!clip_has_notes(&s, 0, 1));                // a note track: its kit words do not count
    s.locations[0].tracks[1].type = TRACK_TYPE_KIT;
    CHECK(clip_has_notes(&s, 0, 1));
    CHECK(clip_set_length(&s, 0, 1, 4) && !clip_has_notes(&s, 0, 1));
    CHECK(clip_set_length(&s, 0, 1, 16) && clip_set_kit(&s, 0, 1, 4, 1u));
    CHECK(!clip_has_notes(&s, 0, 1));                // AC alone hits no voice
}

static void double_17_to_34_copies_both_layers_and_conds(void) {
    CHECK(clip_set_length(&s, 2, 0, 17));
    for (uint16_t i = 0; i < 17; i++) {
        CHECK(clip_set_step(&s, 2, 0, i, (step_t){(uint8_t)(40 + i), 90, STEP_FLAG_ACTIVE, (uint8_t)(i + 1)}));
        CHECK(clip_set_kit(&s, 2, 0, i, 4u | (uint32_t)(i + 1) << 24));
    }
    CHECK(clip_set_step(&s, 2, 0, 20, note(99)));    // hidden: written over
    CHECK(clip_set_step(&s, 2, 0, 40, note(98)));    // past the new length: stays
    s.clips[2][0].plays = 5;
    uint16_t needed = clip_blocks_needed_double(&s, 2, 0);
    CHECK(needed == 4);                              // bars 1 and 2 of both layers; tables are there
    locks = 0;
    CHECK(clip_double(&s, 2, 0));
    CHECK(locks == 1 && s.clips[2][0].length == 34 && s.clips[2][0].plays == 5);
    for (uint16_t i = 0; i < 34; i++) {
        step_t st = clip_get_step(&s, 2, 0, i);
        CHECK(st.note == 40 + i % 17 && st.cond == i % 17 + 1);
        CHECK(clip_get_kit(&s, 2, 0, i) == (4u | (uint32_t)(i % 17 + 1) << 24));
    }
    CHECK(same(clip_get_step(&s, 2, 0, 40), note(98)));
    CHECK(clip_set_length(&s, 2, 0, 300) && clip_double(&s, 2, 0) && s.clips[2][0].length == 512);
    CHECK(clip_get_step(&s, 2, 0, 300).note == 40);
    CHECK(clip_double(&s, 2, 0) && s.clips[2][0].length == 512);
}

static void halve_frees_bars_beyond(void) {
    CHECK(clip_set_length(&s, 0, 20, 300));
    for (uint16_t i = 0; i < 300; i++) CHECK(clip_set_step(&s, 0, 20, i, note((uint8_t)(i % 128))));
    CHECK(clip_set_step(&s, 0, 20, 500, note(1)));   // hidden far beyond
    CHECK(used() == 19 + 1 + 1);
    clip_halve(&s, 0, 20);
    CHECK(s.clips[0][20].length == 150 && clip_bar_mask(&s, 0, 20, CLIP_NOTES) == 0x3FF);
    CHECK(used() == 11);
    CHECK(clip_get_step(&s, 0, 20, 159).note == 159 % 128 && same(clip_get_step(&s, 0, 20, 160), (step_t){0}));
    CHECK(clip_set_length(&s, 0, 20, 1));
    clip_halve(&s, 0, 20);
    CHECK(s.clips[0][20].length == 1 && used() == 1);
}

static void clear_frees_both_layers_keeps_length_and_end(void) {
    CHECK(clip_set_step(&s, 0, 0, 100, note(40)) && clip_set_kit(&s, 0, 0, 3, 4));
    CHECK(clip_set_length(&s, 0, 0, 200));
    s.clips[0][0].end = CLIP_END_NEXT;
    s.clips[0][0].plays = 4;
    s.clips[0][0].target = 9;
    clip_clear(&s, 0, 0);
    CHECK(used() == 0 && s.clips[0][0].length == 200 && s.clips[0][0].end == CLIP_END_NEXT);
    CHECK(s.clips[0][0].plays == 4 && s.clips[0][0].target == 9);
}

static void switched_off_steps_keep_their_bar(void) {
    for (uint16_t i = 32; i < 48; i++) CHECK(clip_set_step(&s, 0, 0, i, note(50)));
    for (uint16_t i = 32; i < 48; i++) {
        step_t st = clip_get_step(&s, 0, 0, i);
        st.flags = 0;
        CHECK(clip_set_step(&s, 0, 0, i, st));
    }
    CHECK(used() == 2 && clip_get_step(&s, 0, 0, 40).note == 50 && !clip_has_notes(&s, 0, 0));
}

static void copy_takes_end_plays_target(void) {
    CHECK(clip_set_length(&s, 1, 2, 40) && clip_set_step(&s, 1, 2, 39, note(77)) && clip_set_kit(&s, 1, 2, 0, 8));
    CHECK(clip_set_step(&s, 1, 2, 60, note(78)));    // hidden steps go too
    s.clips[1][2].end = CLIP_END_STOP;
    s.clips[1][2].plays = 3;
    s.clips[1][2].target = 30;
    s.locations[1].tracks[2].midi_channel = 5;
    CHECK(clip_set_step(&s, 4, 2, 200, note(1)) && clip_set_step(&s, 4, 2, 0, note(2)));
    locks = 0;
    CHECK(clip_copy(&s, 2, 1, 4) && locks == 1);
    CHECK(s.clips[4][2].length == 40 && s.clips[4][2].end == CLIP_END_STOP);
    CHECK(s.clips[4][2].plays == 3 && s.clips[4][2].target == 30);
    CHECK(same(clip_get_step(&s, 4, 2, 39), note(77)) && same(clip_get_step(&s, 4, 2, 60), note(78)));
    CHECK(clip_get_kit(&s, 4, 2, 0) == 8 && clip_bar_mask(&s, 4, 2, CLIP_NOTES) == 0xC);
    CHECK(s.locations[4].tracks[2].midi_channel == 0);
    CHECK(clip_set_step(&s, 4, 2, 39, note(1)) && same(clip_get_step(&s, 1, 2, 39), note(77)));
    CHECK(clip_copy(&s, 2, 9, 4));                   // an empty clip frees the used one
    CHECK(clip_bar_mask(&s, 4, 2, CLIP_NOTES) == 0 && used() == 4);
    CHECK(clip_copy(&s, 2, 1, 1));
}

// One block short, every operation leaves the whole store as it was, byte for byte.
static void pool_exhaustion_changes_nothing(void) {
    CHECK(clip_set_length(&s, 0, 0, 40));
    for (uint16_t i = 0; i < 40; i++) CHECK(clip_set_step(&s, 0, 0, i, note(60)) && clip_set_kit(&s, 0, 0, i, 4));
    // Doubling 40 to 80 needs bars 2-4 of both layers; a copy 3 bars and a table of each.
    CHECK(clip_blocks_needed_double(&s, 0, 0) == 6);
    uint8_t loc = 1, track = 0;
    while (clip_pool_free(&s) > 5) {
        CHECK(clip_set_step(&s, loc, track, 0, note(1)));
        if (track < KIT_TRACK_SLOTS && clip_pool_free(&s) > 5) CHECK(clip_set_kit(&s, loc, track, 0, 4));
        if (++track == NUM_TRACKS) { track = 0; loc++; }
    }
    before = s;
    locks = 0;
    CHECK(!clip_double(&s, 0, 0) && memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(!clip_copy(&s, 0, 0, 31) && memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(clip_set_step(&s, 31, 1, 0, note(1)) && clip_set_step(&s, 31, 2, 0, note(1)));
    CHECK(clip_set_step(&s, 31, 3, 0, note(1)) && clip_set_step(&s, 31, 4, 0, note(1)));
    CHECK(clip_pool_free(&s) == 1);
    before = s;
    CHECK(!clip_set_step(&s, 31, 4, 16, note(1)) && memcmp(&s, &before, sizeof(s)) == 0);   // bar + table
    CHECK(!clip_set_step(&s, 31, 5, 16, note(1)) && memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(clip_set_step(&s, 0, 0, 60, note(1)));     // its table is there
    CHECK(clip_pool_free(&s) == 0);
    before = s;
    locks = 0;
    CHECK(!clip_set_step(&s, 31, 5, 0, note(1)) && memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(!clip_set_kit(&s, 31, 5, 0, 4) && memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(locks == 0);
    CHECK(clip_set_step(&s, 0, 0, 3, note(99)));     // no block needed
    clip_halve(&s, 0, 0);                            // never refused
    CHECK(s.clips[0][0].length == 20 && clip_pool_free(&s) == 3);   // notes: bars 2, 3; kit: bar 2
}

static uint32_t seed = 12345;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }

// Against a plain array of every step of four clips.
static void free_list_survives_random_ops(void) {
    static struct { uint32_t w[2][512]; uint16_t length; } model[2][2], tmp;
    static const uint8_t locs[2] = {0, 31}, tracks[2] = {7, 8};
    memset(model, 0, sizeof(model));
    for (int i = 0; i < 4; i++) model[i / 2][i % 2].length = 16;
    deep_checks = true;
    for (unsigned n = 0; n < 10000; n++) {
        uint8_t l = (uint8_t)rnd(2), t = (uint8_t)rnd(2), loc = locs[l], track = tracks[t];
        uint8_t layers = track < KIT_TRACK_SLOTS ? 2 : 1;
        switch (rnd(12)) {
        case 0: {
            uint16_t length = (uint16_t)(1 + rnd(rnd(2) ? 512 : 40));
            CHECK(clip_set_length(&s, loc, track, length));
            model[l][t].length = length;
            break;
        }
        case 1: {
            uint16_t old = model[l][t].length, len = old * 2 > 512 ? 512 : old * 2;
            CHECK(clip_double(&s, loc, track));
            for (uint16_t i = old; i < len; i++)
                for (int y = 0; y < layers; y++) model[l][t].w[y][i] = model[l][t].w[y][i - old];
            model[l][t].length = len;
            break;
        }
        case 2: {
            uint16_t len = model[l][t].length > 1 ? model[l][t].length / 2 : 1;
            clip_halve(&s, loc, track);
            for (unsigned i = ((len - 1u) / 16 + 1) * 16; i < 512; i++)
                for (int y = 0; y < 2; y++) model[l][t].w[y][i] = 0;
            model[l][t].length = len;
            break;
        }
        case 3:
            if (rnd(4)) break;
            clip_clear(&s, loc, track);
            memset(model[l][t].w, 0, sizeof(model[l][t].w));
            break;
        case 4:
            CHECK(clip_copy(&s, track, loc, locs[!l]));
            tmp = model[l][t];
            model[!l][t] = tmp;
            break;
        default: {
            uint16_t step = (uint16_t)rnd(rnd(2) ? 512 : 48);
            uint32_t word = rnd(3) ? rnd(0xFFFFFF) : 0;
            int layer = layers == 2 && rnd(2);
            step_t st;
            memcpy(&st, &word, 4);
            CHECK(layer ? clip_set_kit(&s, loc, track, step, word) : clip_set_step(&s, loc, track, step, st));
            model[l][t].w[layer][step] = word;
        }
        }
        CHECK(POOL_BLOCKS - reachable() == clip_pool_free(&s));
        if (n % 100) continue;
        check_store();
        for (int i = 0; i < 4; i++) {
            CHECK(s.clips[locs[i / 2]][tracks[i % 2]].length == model[i / 2][i % 2].length);
            for (uint16_t st = 0; st < 512; st++) {
                step_t got = clip_get_step(&s, locs[i / 2], tracks[i % 2], st);
                CHECK(memcmp(&got, &model[i / 2][i % 2].w[0][st], 4) == 0);
                CHECK(clip_get_kit(&s, locs[i / 2], tracks[i % 2], st) == model[i / 2][i % 2].w[1][st]);
            }
        }
    }
    deep_checks = false;
}

#define RUN(test) do { clip_store_init(&s); test(); check_store(); } while (0)

int main(void) {
    sizes();
    RUN(fresh_store_is_empty);
    RUN(first_note_allocates_bar0_root);
    RUN(note_in_bar3_promotes_to_table);
    RUN(zeroing_a_bar_frees_it);
    RUN(table_demotes_when_only_bar0_left);
    RUN(kit_layer_independent);
    RUN(double_17_to_34_copies_both_layers_and_conds);
    RUN(halve_frees_bars_beyond);
    RUN(clear_frees_both_layers_keeps_length_and_end);
    RUN(switched_off_steps_keep_their_bar);
    RUN(copy_takes_end_plays_target);
    RUN(pool_exhaustion_changes_nothing);
    RUN(free_list_survives_random_ops);
    puts("PASS clip store");
    return 0;
}
