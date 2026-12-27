#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "sequencer.h"

/* Minimal global required by sequencer.h */
sequencer_state_t g_seq;
uint32_t clip_lock(void) { return 0; }
void clip_unlock(uint32_t state) { (void)state; }

static step_t at(uint8_t location, uint8_t track, uint8_t step) {
    return clip_get_step(&g_seq.store, location, track, step);
}

static bool all_steps_zero(void) {
    for (int i = 0; i < MAX_PATTERNS; i++)
        for (int t = 0; t < NUM_TRACKS; t++)
            for (int s = 0; s < MAX_CLIP_STEPS; s++) {
                const step_t step = clip_get_step(&g_seq.store, i, t, s);
                if (step.note || step.velocity || step.flags || step.cond) return false;
            }
    return true;
}

static int tests_run = 0;
static int tests_passed = 0;

#define TEST(name) static void name(void)
#define RUN(name) do {                              \
    tests_run++;                                    \
    printf("  %-50s", #name);                       \
    name();                                         \
    tests_passed++;                                 \
    printf("PASS\n");                               \
} while (0)

#define ASSERT_EQ(a, b) do {                         \
    if ((a) != (b)) {                                \
        printf("FAIL\n    %s:%d: %d != %d\n",       \
               __FILE__, __LINE__, (int)(a), (int)(b)); \
        exit(1);                                     \
    }                                                \
} while (0)

#define ASSERT_STR_EQ(a, b) do {                     \
    if (strcmp((a), (b)) != 0) {                     \
        printf("FAIL\n    %s:%d: \"%s\" != \"%s\"\n",\
               __FILE__, __LINE__, (a), (b));        \
        exit(1);                                     \
    }                                                \
} while (0)

#define ASSERT_TRUE(x)  ASSERT_EQ(!!(x), 1)
#define ASSERT_FALSE(x) ASSERT_EQ(!!(x), 0)

/* ── patterns_init ─────────────────────────────────────── */

TEST(test_init_names) {
    patterns_init();
    ASSERT_STR_EQ(g_seq.store.locations[0].name, "PA1");
    ASSERT_STR_EQ(g_seq.store.locations[7].name, "PA8");
    ASSERT_STR_EQ(g_seq.store.locations[31].name, "PD8");
}

TEST(test_init_tracks) {
    patterns_init();
    for (int i = 0; i < MAX_PATTERNS; i++) {
        const location_t *l = &g_seq.store.locations[i];
        for (int t = 0; t < NUM_TRACKS; t++) {
            const track_config_t *tc = &l->tracks[t];
            /* Tracks 1-4 synth, 5-8 drum, the rest synth */
            ASSERT_EQ(tc->type, t >= 4 && t < KIT_TRACK_SLOTS ? TRACK_TYPE_DRUM : TRACK_TYPE_SYNTH);
            ASSERT_EQ(tc->midi_channel, t % 16);
            ASSERT_EQ(tc->drum_note, 36 + t);
            ASSERT_EQ(tc->gate_length_pct, 50);
            ASSERT_FALSE(tc->muted);
            ASSERT_EQ(tc->output_mode, t < NUM_CV_CHANNELS ? OUTPUT_BOTH : OUTPUT_MIDI_ONLY);
            if (t < NUM_CV_CHANNELS) ASSERT_EQ(tc->cv_channel, t);
            ASSERT_EQ(pattern_get_track_length(i, t), STEPS_PER_BAR);
        }
        ASSERT_EQ(l->swing, 50);     /* straight */
    }
}

TEST(test_init_clears_everything) {
    memset(&g_seq.store, 0xFF, sizeof(g_seq.store));
    patterns_init();
    ASSERT_TRUE(all_steps_zero());
    ASSERT_EQ(clip_pool_free(&g_seq.store), POOL_BLOCKS);
}

/* ── pattern_set_step ──────────────────────────────────── */

TEST(test_set_step) {
    patterns_init();
    const uint8_t flags = STEP_FLAG_ACTIVE | STEP_FLAG_ACCENT | STEP_FLAG_SLIDE;
    ASSERT_TRUE(pattern_set_step(4, 2, 15, 72, 127, flags));
    ASSERT_EQ(at(4, 2, 15).note, 72);
    ASSERT_EQ(at(4, 2, 15).velocity, 127);
    ASSERT_EQ(at(4, 2, 15).flags, flags);
    ASSERT_EQ(at(3, 2, 15).flags, 0);
    ASSERT_EQ(at(4, 1, 15).flags, 0);
    ASSERT_TRUE(pattern_set_step(4, 2, 15, 60, 50, STEP_FLAG_ACTIVE | STEP_FLAG_TIE));
    ASSERT_EQ(at(4, 2, 15).note, 60);
    ASSERT_EQ(at(4, 2, 15).velocity, 50);
    ASSERT_EQ(at(4, 2, 15).flags, STEP_FLAG_ACTIVE | STEP_FLAG_TIE);
}

TEST(test_set_step_out_of_range) {
    patterns_init();
    ASSERT_FALSE(pattern_set_step(0, NUM_TRACKS, 0, 60, 100, STEP_FLAG_ACTIVE));
    ASSERT_FALSE(pattern_set_step(MAX_PATTERNS, 0, 0, 60, 100, STEP_FLAG_ACTIVE));
    ASSERT_TRUE(all_steps_zero());
}

/* ── pattern_toggled_step ──────────────────────────────── */

TEST(test_toggle_activates_with_defaults) {
    patterns_init();
    const track_config_t *tracks = g_seq.store.locations[0].tracks;
    step_t s = pattern_toggled_step((step_t){0}, &tracks[4]);
    ASSERT_EQ(s.flags, STEP_FLAG_ACTIVE);
    ASSERT_EQ(s.velocity, 100);
    ASSERT_EQ(s.note, tracks[4].drum_note);
    s = pattern_toggled_step((step_t){0}, &tracks[0]);
    ASSERT_EQ(s.flags, STEP_FLAG_ACTIVE);
    ASSERT_EQ(s.velocity, 100);
    ASSERT_EQ(s.note, 60);
    s = pattern_toggled_step((step_t){.velocity = 80}, &tracks[0]);
    ASSERT_EQ(s.velocity, 80);
}

TEST(test_toggle_off_keeps_the_note) {
    patterns_init();
    const step_t on = {.note = 72, .velocity = 110, .flags = STEP_FLAG_ACTIVE | STEP_FLAG_SLIDE};
    const step_t s = pattern_toggled_step(on, &g_seq.store.locations[0].tracks[0]);
    ASSERT_EQ(s.flags, STEP_FLAG_SLIDE);
    ASSERT_EQ(s.note, 72);
    ASSERT_EQ(s.velocity, 110);
}

/* ── Lengths and banks ─────────────────────────────────── */

TEST(test_track_length_per_clip) {
    patterns_init();
    pattern_set_track_length(0, 0, 7);
    pattern_set_track_length(0, 1, 13);
    ASSERT_EQ(pattern_get_track_length(0, 0), 7);
    ASSERT_EQ(pattern_get_track_length(0, 1), 13);
    ASSERT_EQ(pattern_get_track_length(0, 2), STEPS_PER_BAR);
    ASSERT_EQ(pattern_get_track_length(1, 0), STEPS_PER_BAR);
}

TEST(test_track_length_clamps) {
    patterns_init();
    pattern_set_track_length(0, 0, 0);
    ASSERT_EQ(pattern_get_track_length(0, 0), 1);
    pattern_set_track_length(0, 0, 99);
    ASSERT_EQ(pattern_get_track_length(0, 0), STEPS_PER_BAR);
    pattern_set_track_length(0, NUM_TRACKS, 4);
    ASSERT_EQ(pattern_get_track_length(0, NUM_TRACKS), STEPS_PER_BAR);
}

TEST(test_banks) {
    ASSERT_EQ(pattern_bank(9), 1);
    ASSERT_EQ(pattern_slot(9), 1);
    ASSERT_EQ(pattern_make_index(3, 7), 31);
    ASSERT_EQ(pattern_make_index(9, 9), 31);
}

/* ── Main ────────────────────────────────────────────────── */

int main(void) {
    printf("\n=== rebirth pattern unit tests ===\n\n");
    RUN(test_init_names);
    RUN(test_init_tracks);
    RUN(test_init_clears_everything);
    RUN(test_set_step);
    RUN(test_set_step_out_of_range);
    RUN(test_toggle_activates_with_defaults);
    RUN(test_toggle_off_keeps_the_note);
    RUN(test_track_length_per_clip);
    RUN(test_track_length_clamps);
    RUN(test_banks);

    printf("\n  %d/%d tests passed\n\n", tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
