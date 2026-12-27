#ifndef CLIP_H
#define CLIP_H

// The clip store: the steps of every clip (one track at one location), a bar of
// 16 at a time, in one pool of 64-byte blocks. A bar without a note costs
// nothing. See ARCHITECTURE.md, "Clip store".
//
// Plain C, no hardware. Core 0 alone writes, allocates and frees. The timer
// (core 1) reads while core 0 writes, so every change that it could see is made
// between clip_lock() and clip_unlock(), whole; blocks are filled before they
// are linked in and freed after they are taken out. Call the functions that
// change the store with no lock held.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "seq_types.h"

// Step flags
#define STEP_FLAG_ACTIVE    (1 << 0)    // Step triggers
#define STEP_FLAG_ACCENT    (1 << 1)    // Accent (higher velocity)
#define STEP_FLAG_SLIDE     (1 << 2)    // Legato/slide to next step
#define STEP_FLAG_TIE       (1 << 3)    // Tie to next step (no retrigger)

typedef struct {
    uint8_t note;           // MIDI note 0–127
    uint8_t velocity;       // 0–127
    uint8_t flags;          // STEP_FLAG_*; bits 4-7 zero
    uint8_t cond;           // trig condition, 0 = always (no other value yet)
} step_t;

typedef union {
    step_t   step[STEPS_PER_BAR];   // a bar of notes
    uint32_t kit[STEPS_PER_BAR];    // a bar of kit step words; any bar as words
    uint16_t bar[CLIP_BARS];        // a table: the block of each bar, or BLOCK_NONE
    uint16_t next_free;             // while free: the next free block, or BLOCK_NONE
} block_t;

// What a clip does after its last step. Only LOOP plays so far.
typedef enum { CLIP_END_LOOP, CLIP_END_STOP, CLIP_END_NEXT, CLIP_END_COUNT } clip_end_t;
#define CLIP_PLAYS_MAX 99

// `root`, here and in kit_root: BLOCK_NONE (nothing stored), the block of bar 0
// (nothing stored past it), or ROOT_TABLE | the block of a table of the bars.
typedef struct {
    uint16_t root;
    uint16_t length;        // 1 to MAX_CLIP_STEPS; steps past it stay stored
    uint8_t  end;           // clip_end_t
    uint8_t  plays;         // 1 to CLIP_PLAYS_MAX, for STOP and NEXT
    uint8_t  target;        // the location NEXT goes to
    uint8_t  reserved;      // zero
} clip_t;

// What a location holds besides its clips.
typedef struct {
    track_config_t tracks[NUM_TRACKS];
    uint8_t        swing;           // 0–99, percentage of swing
    char           name[9];         // 8 chars + null
} location_t;

typedef struct {
    location_t locations[MAX_PATTERNS];
    clip_t     clips[MAX_PATTERNS][NUM_TRACKS];
    uint16_t   kit_root[MAX_PATTERNS][KIT_TRACK_SLOTS]; // the kit words of tracks 1-8
    block_t    pool[POOL_BLOCKS];
    uint16_t   free_head, free_count;
} clip_store_t;

_Static_assert(sizeof(step_t) == 4 && sizeof(block_t) == 64 && sizeof(clip_t) == 8,
               "the clip store's records");

// A clip has two layers of steps: notes, and on tracks 1-8 kit words. Both are
// kept whatever the track's type.
typedef enum { CLIP_NOTES, CLIP_KIT } clip_layer_t;

// The store's lock, held for the short sections described above. Provided by
// the store's owner (shared_state.c: seq_lock).
uint32_t clip_lock(void);
void clip_unlock(uint32_t state);

// Every clip empty, 16 steps, LOOP, plays 1, target the next location; every
// block free; the locations zero.
void clip_store_init(clip_store_t *s);

// One step. A step not stored, or out of range, reads as zero.
step_t clip_get_step(const clip_store_t *s, uint8_t loc, uint8_t track, uint16_t step);
uint32_t clip_get_kit(const clip_store_t *s, uint8_t loc, uint8_t slot, uint16_t step);

// The block of the bar `step` is in, or NULL when it is not stored. The timer calls
// it, in RAM, under the store's lock.
static inline const block_t *clip_find_block(const clip_store_t *s, uint16_t root, uint16_t step) {
    if (root == BLOCK_NONE) return NULL;
    if (root & ROOT_TABLE) {
        root = s->pool[root & ~ROOT_TABLE].bar[step / STEPS_PER_BAR];
        return root == BLOCK_NONE ? NULL : &s->pool[root];
    }
    return step < STEPS_PER_BAR ? &s->pool[root] : NULL;
}

// The 16 steps of a bar, for core 0 to read until its next change to the store.
// Never NULL: a bar not stored gives a bar of zeros.
const step_t *clip_bar_steps(const clip_store_t *s, uint8_t loc, uint8_t track, uint8_t bar);
const uint32_t *clip_bar_kit(const clip_store_t *s, uint8_t loc, uint8_t slot, uint8_t bar);
// Bit b: bar b of the layer is stored.
uint32_t clip_bar_mask(const clip_store_t *s, uint8_t loc, uint8_t track, clip_layer_t layer);

// The changes below that return bool return false, with nothing changed, when
// the pool has too few free blocks, or for an argument out of range.
bool clip_set_step(clip_store_t *s, uint8_t loc, uint8_t track, uint16_t step, step_t value);
bool clip_set_kit(clip_store_t *s, uint8_t loc, uint8_t slot, uint16_t step, uint32_t word);
// A whole bar as 16 words (a step_t is its word in memory).
bool clip_set_bar(clip_store_t *s, uint8_t loc, uint8_t track, clip_layer_t layer, uint8_t bar,
                  const uint32_t words[STEPS_PER_BAR]);
// Never allocates or frees: the steps past the length stay stored.
bool clip_set_length(clip_store_t *s, uint8_t loc, uint8_t track, uint16_t length);
// Twice the length (at most MAX_CLIP_STEPS), each new step a copy of the step
// one old length before it.
bool clip_double(clip_store_t *s, uint8_t loc, uint8_t track);
uint16_t clip_blocks_needed_double(const clip_store_t *s, uint8_t loc, uint8_t track);
// Half the length (at least 1); the bars wholly past it are freed.
void clip_halve(clip_store_t *s, uint8_t loc, uint8_t track);
// Both layers, the length, the end, plays and target; not the track's settings.
bool clip_copy(clip_store_t *s, uint8_t track, uint8_t from, uint8_t to);
// Frees both layers; the length, the end, plays and target stay.
void clip_clear(clip_store_t *s, uint8_t loc, uint8_t track);

uint16_t clip_pool_free(const clip_store_t *s);
// An active step, or on a kit cell a voice hit, within the length.
bool clip_has_notes(const clip_store_t *s, uint8_t loc, uint8_t track);

#endif
