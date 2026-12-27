#include <stdio.h>
#include "sequencer.h"

// A location's settings at power-up; its clips are not touched.
static void location_init(location_t *l, uint8_t index) {
    for (int t = 0; t < NUM_TRACKS; t++) {
        l->tracks[t].type = (t < 4 || t >= KIT_TRACK_SLOTS) ? TRACK_TYPE_SYNTH : TRACK_TYPE_DRUM;
        l->tracks[t].midi_channel = t % 16;
        l->tracks[t].drum_note = 36 + t;   // C1, C#1, D1...
        l->tracks[t].output_mode = (t < NUM_CV_CHANNELS) ? OUTPUT_BOTH : OUTPUT_MIDI_ONLY;
        l->tracks[t].cv_channel = (t < NUM_CV_CHANNELS) ? t : 0;
        l->tracks[t].gate_length_pct = 50;
        l->tracks[t].muted = false;
    }
    l->swing = 50;  // Straight (no swing)
    snprintf(l->name, sizeof(l->name), "P%c%d",
             'A' + pattern_bank(index), pattern_slot(index) + 1);
}

void patterns_init(void) {
    clip_store_init(&g_seq.store);
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) location_init(&g_seq.store.locations[i], i);
}

bool pattern_set_step(uint8_t location, uint8_t track, uint8_t step,
                      uint8_t note, uint8_t velocity, uint8_t flags) {
    step_t s = clip_get_step(&g_seq.store, location, track, step);
    s.note = note;
    s.velocity = velocity;
    s.flags = flags;
    return clip_set_step(&g_seq.store, location, track, step, s);
}

step_t pattern_toggled_step(step_t s, const track_config_t *config) {
    s.flags ^= STEP_FLAG_ACTIVE;
    if (s.flags & STEP_FLAG_ACTIVE) {
        // Set defaults when activating
        if (s.velocity == 0) s.velocity = 100;
        if (s.note == 0 && config->type == TRACK_TYPE_DRUM) s.note = config->drum_note;
        if (s.note == 0) s.note = 60;  // Middle C default for synth
    }
    return s;
}

uint16_t pattern_get_track_length(uint8_t location, uint8_t track) {
    if (location >= MAX_PATTERNS || track >= NUM_TRACKS) return STEPS_PER_BAR;
    return g_seq.store.clips[location][track].length;
}

void pattern_set_track_length(uint8_t location, uint8_t track, uint16_t length) {
    if (length < 1) length = 1;
    if (length > STEPS_PER_BAR) length = STEPS_PER_BAR;
    clip_set_length(&g_seq.store, location, track, length);
}

uint8_t pattern_bank(uint8_t pattern_index) {
    if (pattern_index >= MAX_PATTERNS) pattern_index = MAX_PATTERNS - 1;
    return pattern_index / PATTERNS_PER_BANK;
}

uint8_t pattern_slot(uint8_t pattern_index) {
    if (pattern_index >= MAX_PATTERNS) pattern_index = MAX_PATTERNS - 1;
    return pattern_index % PATTERNS_PER_BANK;
}

uint8_t pattern_make_index(uint8_t bank, uint8_t slot) {
    if (bank >= PATTERN_BANKS) bank = PATTERN_BANKS - 1;
    if (slot >= PATTERNS_PER_BANK) slot = PATTERNS_PER_BANK - 1;
    return (uint8_t)(bank * PATTERNS_PER_BANK + slot);
}
