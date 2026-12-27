#include <string.h>
#include "clip.h"

_Static_assert(CLIP_BARS == 32, "a bar mask is 32 bits, a table one block");
_Static_assert(POOL_BLOCKS <= ROOT_TABLE, "a block index leaves the table bit free");

static const block_t empty_bar;

// ─── Free blocks ────────────────────────────────────────────────

// A zeroed block. The caller has checked free_count.
static uint16_t take_block(clip_store_t *s) {
    uint16_t block = s->free_head;
    s->free_head = s->pool[block].next_free;
    s->free_count--;
    memset(&s->pool[block], 0, sizeof(s->pool[block]));
    return block;
}

static void give_block(clip_store_t *s, uint16_t block) {
    s->pool[block].next_free = s->free_head;
    s->free_head = block;
    s->free_count++;
}

// ─── Reading ────────────────────────────────────────────────────

static bool is_table(uint16_t root) {
    return root != BLOCK_NONE && (root & ROOT_TABLE);
}

static uint16_t bar_block(const clip_store_t *s, uint16_t root, uint8_t bar) {
    if (is_table(root)) return s->pool[root & ~ROOT_TABLE].bar[bar];
    return bar == 0 ? root : BLOCK_NONE;
}

static const block_t *read_bar(const clip_store_t *s, uint16_t root, uint8_t bar) {
    if (bar >= CLIP_BARS) return &empty_bar;
    const block_t *block = clip_find_block(s, root, (uint16_t)(bar * STEPS_PER_BAR));
    return block ? block : &empty_bar;
}

static bool valid(uint8_t loc, uint8_t track) {
    return loc < MAX_PATTERNS && track < NUM_TRACKS;
}

static uint16_t root_of(const clip_store_t *s, uint8_t loc, uint8_t track, clip_layer_t layer) {
    if (!valid(loc, track)) return BLOCK_NONE;
    if (layer == CLIP_NOTES) return s->clips[loc][track].root;
    return track < KIT_TRACK_SLOTS ? s->kit_root[loc][track] : BLOCK_NONE;
}

const step_t *clip_bar_steps(const clip_store_t *s, uint8_t loc, uint8_t track, uint8_t bar) {
    return read_bar(s, root_of(s, loc, track, CLIP_NOTES), bar)->step;
}

const uint32_t *clip_bar_kit(const clip_store_t *s, uint8_t loc, uint8_t slot, uint8_t bar) {
    return read_bar(s, root_of(s, loc, slot, CLIP_KIT), bar)->kit;
}

step_t clip_get_step(const clip_store_t *s, uint8_t loc, uint8_t track, uint16_t step) {
    if (step >= MAX_CLIP_STEPS) return empty_bar.step[0];
    return clip_bar_steps(s, loc, track, (uint8_t)(step / STEPS_PER_BAR))[step % STEPS_PER_BAR];
}

uint32_t clip_get_kit(const clip_store_t *s, uint8_t loc, uint8_t slot, uint16_t step) {
    if (step >= MAX_CLIP_STEPS) return 0;
    return clip_bar_kit(s, loc, slot, (uint8_t)(step / STEPS_PER_BAR))[step % STEPS_PER_BAR];
}

uint32_t clip_bar_mask(const clip_store_t *s, uint8_t loc, uint8_t track, clip_layer_t layer) {
    uint16_t root = root_of(s, loc, track, layer);
    uint32_t mask = 0;
    for (uint8_t bar = 0; bar < CLIP_BARS; bar++) {
        if (bar_block(s, root, bar) != BLOCK_NONE) mask |= UINT32_C(1) << bar;
    }
    return mask;
}

uint16_t clip_pool_free(const clip_store_t *s) {
    return s->free_count;
}

bool clip_has_notes(const clip_store_t *s, uint8_t loc, uint8_t track) {
    if (!valid(loc, track)) return false;
    const bool kit = track < KIT_TRACK_SLOTS &&
                     s->locations[loc].tracks[track].type == TRACK_TYPE_KIT;
    const uint16_t root = root_of(s, loc, track, kit ? CLIP_KIT : CLIP_NOTES);
    const uint16_t length = s->clips[loc][track].length;
    for (uint16_t first = 0; first < length; first += STEPS_PER_BAR) {
        const block_t *bar = read_bar(s, root, (uint8_t)(first / STEPS_PER_BAR));
        for (uint16_t i = 0; i < STEPS_PER_BAR && first + i < length; i++) {
            if (kit ? (bar->kit[i] & 0x00FFFFFCu) != 0
                    : (bar->step[i].flags & STEP_FLAG_ACTIVE) != 0) return true;
        }
    }
    return false;
}

// ─── Changing whole bars ────────────────────────────────────────
// A change is planned on a copy of each layer's bar list: bars[] starts as the
// blocks linked now, new blocks are put in it already filled, and publish()
// links the lists in, with the clip's fields, in one locked section.

typedef struct {
    uint16_t *root;
    uint16_t old[CLIP_BARS], bars[CLIP_BARS];
} layer_plan_t;

static void plan_layer(const clip_store_t *s, layer_plan_t *p, uint16_t *root) {
    p->root = root;
    for (uint8_t bar = 0; bar < CLIP_BARS; bar++) p->old[bar] = bar_block(s, *root, bar);
    memcpy(p->bars, p->old, sizeof(p->bars));
}

// The layers of a clip; returns how many (tracks 1-8 have the kit layer too).
static uint8_t plan_clip(clip_store_t *s, layer_plan_t p[2], uint8_t loc, uint8_t track) {
    plan_layer(s, &p[0], &s->clips[loc][track].root);
    if (track >= KIT_TRACK_SLOTS) return 1;
    plan_layer(s, &p[1], &s->kit_root[loc][track]);
    return 2;
}

static bool past_bar0(const uint16_t bars[CLIP_BARS]) {
    for (uint8_t bar = 1; bar < CLIP_BARS; bar++) if (bars[bar] != BLOCK_NONE) return true;
    return false;
}

// Links the planned bars, with `fields` for the clip when it is not NULL (its
// root is not read). A layer that gets its first bar past bar 0 takes a block
// for a table: the caller has counted it. The blocks left out are freed.
static void publish(clip_store_t *s, layer_plan_t *plans, uint8_t layers,
                    clip_t *clip, const clip_t *fields) {
    uint16_t root[2], freed_table[2];
    bool in_place[2];
    for (uint8_t l = 0; l < layers; l++) {
        const layer_plan_t *p = &plans[l];
        const bool had_table = is_table(*p->root), table = past_bar0(p->bars);
        in_place[l] = had_table && table;
        freed_table[l] = had_table && !table ? (uint16_t)(*p->root & ~ROOT_TABLE) : BLOCK_NONE;
        if (in_place[l]) {
            root[l] = *p->root;
        } else if (table) {
            uint16_t block = take_block(s);
            memcpy(s->pool[block].bar, p->bars, sizeof(p->bars));
            root[l] = (uint16_t)(ROOT_TABLE | block);
        } else {
            root[l] = p->bars[0];
        }
    }

    uint32_t lock = clip_lock();
    for (uint8_t l = 0; l < layers; l++) {
        if (in_place[l]) {
            uint16_t *linked = s->pool[root[l] & ~ROOT_TABLE].bar;
            for (uint8_t bar = 0; bar < CLIP_BARS; bar++) linked[bar] = plans[l].bars[bar];
        }
        *plans[l].root = root[l];
    }
    if (fields) {
        clip->length = fields->length;
        clip->end = fields->end;
        clip->plays = fields->plays;
        clip->target = fields->target;
    }
    clip_unlock(lock);

    for (uint8_t l = 0; l < layers; l++) {
        for (uint8_t bar = 0; bar < CLIP_BARS; bar++) {
            uint16_t old = plans[l].old[bar];
            if (old != BLOCK_NONE && old != plans[l].bars[bar]) give_block(s, old);
        }
        if (freed_table[l] != BLOCK_NONE) give_block(s, freed_table[l]);
    }
}

static bool all_zero(const uint32_t words[STEPS_PER_BAR]) {
    uint32_t any = 0;
    for (uint8_t i = 0; i < STEPS_PER_BAR; i++) any |= words[i];
    return any == 0;
}

static bool set_bar(clip_store_t *s, uint16_t *root, uint8_t bar, const uint32_t words[STEPS_PER_BAR]) {
    layer_plan_t p;
    plan_layer(s, &p, root);
    if (all_zero(words)) {
        if (p.old[bar] == BLOCK_NONE) return true;
        p.bars[bar] = BLOCK_NONE;
    } else {
        const uint16_t needed = (uint16_t)(1u + (bar > 0 && !is_table(*root)));
        if (needed > s->free_count) return false;
        uint32_t copy[STEPS_PER_BAR];
        memcpy(copy, words, sizeof(copy));      // `words` may be in the store
        p.bars[bar] = take_block(s);
        memcpy(s->pool[p.bars[bar]].kit, copy, sizeof(copy));
    }
    publish(s, &p, 1, NULL, NULL);
    return true;
}

static uint16_t *root_for_change(clip_store_t *s, uint8_t loc, uint8_t track, clip_layer_t layer) {
    if (!valid(loc, track)) return NULL;
    if (layer == CLIP_NOTES) return &s->clips[loc][track].root;
    return track < KIT_TRACK_SLOTS ? &s->kit_root[loc][track] : NULL;
}

bool clip_set_bar(clip_store_t *s, uint8_t loc, uint8_t track, clip_layer_t layer, uint8_t bar,
                  const uint32_t words[STEPS_PER_BAR]) {
    uint16_t *root = root_for_change(s, loc, track, layer);
    return root && bar < CLIP_BARS && set_bar(s, root, bar, words);
}

// ─── One step ───────────────────────────────────────────────────

static bool set_word(clip_store_t *s, uint16_t *root, uint16_t step, uint32_t word) {
    if (!root || step >= MAX_CLIP_STEPS) return false;
    const uint8_t bar = (uint8_t)(step / STEPS_PER_BAR), i = step % STEPS_PER_BAR;
    const uint16_t block = bar_block(s, *root, bar);
    uint32_t words[STEPS_PER_BAR];
    memcpy(words, read_bar(s, *root, bar)->kit, sizeof(words));
    words[i] = word;
    // A new bar, or one that empties, changes the links; a step in a stored bar
    // is written in place.
    if (block == BLOCK_NONE || all_zero(words)) return set_bar(s, root, bar, words);
    uint32_t lock = clip_lock();
    s->pool[block].kit[i] = word;
    clip_unlock(lock);
    return true;
}

bool clip_set_step(clip_store_t *s, uint8_t loc, uint8_t track, uint16_t step, step_t value) {
    uint32_t word;
    memcpy(&word, &value, sizeof(word));
    return set_word(s, root_for_change(s, loc, track, CLIP_NOTES), step, word);
}

bool clip_set_kit(clip_store_t *s, uint8_t loc, uint8_t slot, uint16_t step, uint32_t word) {
    return set_word(s, root_for_change(s, loc, slot, CLIP_KIT), step, word);
}

// ─── Whole clips ────────────────────────────────────────────────

bool clip_set_length(clip_store_t *s, uint8_t loc, uint8_t track, uint16_t length) {
    if (!valid(loc, track) || length < 1 || length > MAX_CLIP_STEPS) return false;
    uint32_t lock = clip_lock();
    s->clips[loc][track].length = length;
    clip_unlock(lock);
    return true;
}

static uint16_t doubled(uint16_t length) {
    return length > MAX_CLIP_STEPS / 2 ? MAX_CLIP_STEPS : (uint16_t)(2 * length);
}

static uint32_t linked_word(const clip_store_t *s, const uint16_t bars[CLIP_BARS], uint16_t step) {
    uint16_t block = bars[step / STEPS_PER_BAR];
    return block == BLOCK_NONE ? 0 : s->pool[block].kit[step % STEPS_PER_BAR];
}

// Bar `bar` of a layer once its clip of `length` steps is doubled.
static void doubled_bar(const clip_store_t *s, const layer_plan_t *p, uint16_t length, uint8_t bar,
                        uint32_t words[STEPS_PER_BAR]) {
    for (uint8_t i = 0; i < STEPS_PER_BAR; i++) {
        uint16_t step = (uint16_t)(bar * STEPS_PER_BAR + i);
        bool copied = step >= length && step < doubled(length);
        words[i] = linked_word(s, p->old, copied ? (uint16_t)(step - length) : step);
    }
}

// The blocks a doubling takes before it frees those it replaces.
static uint16_t needed_double(const clip_store_t *s, const layer_plan_t *plans, uint8_t layers,
                              uint16_t length) {
    uint16_t needed = 0;
    const uint8_t last = (uint8_t)((doubled(length) - 1) / STEPS_PER_BAR);
    for (uint8_t l = 0; l < layers; l++) {
        bool later = false;
        for (uint8_t bar = (uint8_t)(length / STEPS_PER_BAR); bar <= last; bar++) {
            uint32_t words[STEPS_PER_BAR];
            doubled_bar(s, &plans[l], length, bar, words);
            if (all_zero(words)) continue;
            needed++;
            if (bar > 0) later = true;
        }
        if (later && !is_table(*plans[l].root)) needed++;
    }
    return needed;
}

uint16_t clip_blocks_needed_double(const clip_store_t *s, uint8_t loc, uint8_t track) {
    if (!valid(loc, track)) return 0;
    layer_plan_t p[2];
    // plan_clip() only reads the store.
    uint8_t layers = plan_clip((clip_store_t *)s, p, loc, track);
    return needed_double(s, p, layers, s->clips[loc][track].length);
}

bool clip_double(clip_store_t *s, uint8_t loc, uint8_t track) {
    if (!valid(loc, track)) return false;
    clip_t *clip = &s->clips[loc][track];
    const uint16_t length = clip->length;
    if (length == MAX_CLIP_STEPS) return true;
    layer_plan_t p[2];
    uint8_t layers = plan_clip(s, p, loc, track);
    if (needed_double(s, p, layers, length) > s->free_count) return false;
    clip_t fields = *clip;
    fields.length = doubled(length);
    const uint8_t last = (uint8_t)((fields.length - 1) / STEPS_PER_BAR);
    for (uint8_t l = 0; l < layers; l++) {
        for (uint8_t bar = (uint8_t)(length / STEPS_PER_BAR); bar <= last; bar++) {
            uint32_t words[STEPS_PER_BAR];
            doubled_bar(s, &p[l], length, bar, words);
            p[l].bars[bar] = BLOCK_NONE;
            if (all_zero(words)) continue;
            p[l].bars[bar] = take_block(s);
            memcpy(s->pool[p[l].bars[bar]].kit, words, sizeof(words));
        }
    }
    publish(s, p, layers, clip, &fields);
    return true;
}

void clip_halve(clip_store_t *s, uint8_t loc, uint8_t track) {
    if (!valid(loc, track)) return;
    clip_t *clip = &s->clips[loc][track];
    clip_t fields = *clip;
    fields.length = clip->length > 1 ? clip->length / 2 : 1;
    layer_plan_t p[2];
    uint8_t layers = plan_clip(s, p, loc, track);
    for (uint8_t l = 0; l < layers; l++) {
        for (uint8_t bar = (uint8_t)((fields.length - 1) / STEPS_PER_BAR + 1); bar < CLIP_BARS; bar++) {
            p[l].bars[bar] = BLOCK_NONE;
        }
    }
    publish(s, p, layers, clip, &fields);   // takes no block: fewer bars than before
}

void clip_clear(clip_store_t *s, uint8_t loc, uint8_t track) {
    if (!valid(loc, track)) return;
    layer_plan_t p[2];
    uint8_t layers = plan_clip(s, p, loc, track);
    for (uint8_t l = 0; l < layers; l++) memset(p[l].bars, 0xFF, sizeof(p[l].bars));
    publish(s, p, layers, NULL, NULL);
}

bool clip_copy(clip_store_t *s, uint8_t track, uint8_t from, uint8_t to) {
    if (!valid(from, track) || !valid(to, track)) return false;
    if (from == to) return true;
    layer_plan_t src[2], dst[2];
    uint8_t layers = plan_clip(s, src, from, track);
    plan_clip(s, dst, to, track);
    uint16_t needed = 0;
    for (uint8_t l = 0; l < layers; l++) {
        for (uint8_t bar = 0; bar < CLIP_BARS; bar++) needed += src[l].old[bar] != BLOCK_NONE;
        needed += past_bar0(src[l].old) && !is_table(*dst[l].root);
    }
    if (needed > s->free_count) return false;
    for (uint8_t l = 0; l < layers; l++) {
        for (uint8_t bar = 0; bar < CLIP_BARS; bar++) {
            uint16_t block = src[l].old[bar];
            dst[l].bars[bar] = block == BLOCK_NONE ? BLOCK_NONE : take_block(s);
            if (block != BLOCK_NONE) s->pool[dst[l].bars[bar]] = s->pool[block];
        }
    }
    publish(s, dst, layers, &s->clips[to][track], &s->clips[from][track]);
    return true;
}

void clip_store_init(clip_store_t *s) {
    memset(s, 0, sizeof(*s));
    memset(s->kit_root, 0xFF, sizeof(s->kit_root));
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        for (uint8_t track = 0; track < NUM_TRACKS; track++) {
            s->clips[loc][track] = (clip_t){
                .root = BLOCK_NONE,
                .length = STEPS_PER_BAR,
                .end = CLIP_END_LOOP,
                .plays = 1,
                .target = (uint8_t)((loc + 1) % MAX_PATTERNS),
            };
        }
    }
    for (uint16_t block = 0; block < POOL_BLOCKS; block++) {
        s->pool[block].next_free = block + 1 < POOL_BLOCKS ? (uint16_t)(block + 1) : BLOCK_NONE;
    }
    s->free_head = 0;
    s->free_count = POOL_BLOCKS;
}
