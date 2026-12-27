#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fakes/fake_hardware.h"
#include "../src/flash_storage.c"
#include "kit.h"
#include "saved_images.h"

sequencer_state_t g_seq;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); exit(1); } } while (0)

static unsigned resync_calls, mcp_resync_calls, encoder_resync_calls;
void panel_input_resync(void) { resync_calls++; }
void mcp23017_resync(void) { mcp_resync_calls++; }
void encoder_resync(void) { encoder_resync_calls++; }

// Every input is resynced together: panel keys, step buttons, encoder buttons.
static bool all_inputs_resynced(unsigned times) {
    return resync_calls == times && mcp_resync_calls == times && encoder_resync_calls == times;
}

#define IMG (fake_flash + STORE_OFFSET)
#define OLD_BYTES (128u * 1024)
// No eight-track save: a load has only the current slot to go by.
static void no_old_save(void) {
    memset(fake_flash + OLD_STORE, 0xff, OLD_BYTES);
}

static void test_save_resyncs_panel_input(void) {
    resync_calls = mcp_resync_calls = encoder_resync_calls = 0;
    CHECK(flash_storage_save());
    CHECK(all_inputs_resynced(1));
    // A refused save (playing) must not resync.
    transport_start();
    CHECK(!flash_storage_save());
    transport_stop();
    CHECK(all_inputs_resynced(1));
    // A save that reached the lockout resyncs even if it fails validation.
    resync_calls = mcp_resync_calls = encoder_resync_calls = 0;
    fake_flash_programs = 0;
    fake_flash_program_limit = 2;
    CHECK(!flash_storage_save());
    fake_flash_program_limit = UINT32_MAX;
    CHECK(all_inputs_resynced(1));
    CHECK(flash_storage_save());
}

static void test_load_resyncs_panel_input(void) {
    no_old_save();
    resync_calls = mcp_resync_calls = encoder_resync_calls = 0;
    CHECK(flash_storage_load());
    CHECK(all_inputs_resynced(1));
    IMG[V9_LOCS] ^= 1;
    CHECK(!flash_storage_load());
    IMG[V9_LOCS] ^= 1;
    CHECK(all_inputs_resynced(1));
}

// ─── Image helpers ─────────────────────────────────────────────

static flat_project_t flat;             // what the writers of earlier formats save

typedef struct {
    clip_store_t store;
    song_t       song;
    kit_config_t kits[NUM_TRACKS];
} project_t;
static project_t snap;
static void ram_take(void) {
    memcpy(&snap.store, &g_seq.store, sizeof(snap.store));
    memcpy(&snap.song, &g_seq.song, sizeof(snap.song));
    memcpy(snap.kits, g_seq.kit_config, sizeof(snap.kits));
}
static void ram_restore(void) {
    memcpy(&g_seq.store, &snap.store, sizeof(snap.store));
    memcpy(&g_seq.song, &snap.song, sizeof(snap.song));
    memcpy(g_seq.kit_config, snap.kits, sizeof(snap.kits));
}

static bool track_configs_equal(const track_config_t *x, const track_config_t *y) {
    return x->type == y->type && x->midi_channel == y->midi_channel &&
           x->drum_note == y->drum_note && x->output_mode == y->output_mode &&
           x->cv_channel == y->cv_channel && x->gate_length_pct == y->gate_length_pct &&
           x->muted == y->muted;
}

// The same project, wherever in the pool its bars are.
static bool stores_equal(const clip_store_t *a, const clip_store_t *b) {
    if (clip_pool_free(a) != clip_pool_free(b)) return false;
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        const location_t *x = &a->locations[i], *y = &b->locations[i];
        if (x->swing != y->swing || strcmp(x->name, y->name)) return false;
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            const clip_t *c = &a->clips[i][t], *d = &b->clips[i][t];
            if (!track_configs_equal(&x->tracks[t], &y->tracks[t]) || c->length != d->length ||
                c->end != d->end || c->plays != d->plays || c->target != d->target ||
                c->reserved != d->reserved ||
                clip_bar_mask(a, i, t, CLIP_NOTES) != clip_bar_mask(b, i, t, CLIP_NOTES) ||
                clip_bar_mask(a, i, t, CLIP_KIT) != clip_bar_mask(b, i, t, CLIP_KIT)) return false;
            for (uint8_t bar = 0; bar < CLIP_BARS; bar++) {
                if (memcmp(clip_bar_steps(a, i, t, bar), clip_bar_steps(b, i, t, bar), V9_BAR_BYTES) ||
                    memcmp(clip_bar_kit(a, i, t, bar), clip_bar_kit(b, i, t, bar), V9_BAR_BYTES)) return false;
            }
        }
    }
    return true;
}

// Every row past the song's is zero, and every row's padding.
// Every row past the song's is zero, and every row's padding.
static bool song_canonical(const song_t *song) {
    static const song_entry_t empty;
    for (unsigned i = 0; i < MAX_SONG_ENTRIES; i++) {
        const song_entry_t *e = &song->entries[i];
        if (i >= song->length ? memcmp(e, &empty, sizeof(empty)) != 0
                              : (e->_pad[0] | e->_pad[1] | e->_pad[2]) != 0) return false;
    }
    return true;
}

static bool songs_equal(const song_t *a, const song_t *b) {
    if (a->length != b->length || a->end_mode != b->end_mode || strcmp(a->name, b->name)) return false;
    for (unsigned i = 0; i < a->length; i++) {
        if (a->entries[i].repeats != b->entries[i].repeats ||
            memcmp(a->entries[i].pattern_index, b->entries[i].pattern_index, NUM_TRACKS)) return false;
    }
    return true;
}

static bool ram_unchanged(void) {
    return stores_equal(&g_seq.store, &snap.store) && songs_equal(&g_seq.song, &snap.song) &&
           memcmp(g_seq.kit_config, snap.kits, sizeof(snap.kits)) == 0;
}

// The flat project as version 4, 5 or 6, the current slot blank.
static void write_legacy_image(uint8_t version) {
    memset(IMG, 0xff, STORE_ERASE);
    write_eight_track_image(fake_flash + OLD_STORE, &flat, version);
}

static void reseal_golden(uint8_t version) {
    const bool v8 = version == 8;
    ((store_header_t *)IMG)->checksum =
        golden_checksum(IMG, v8 ? V8_GOLDEN_SONG_BYTES : V7_GOLDEN_SONG_BYTES,
                        v8 ? V8_GOLDEN_KITS : V7_GOLDEN_KITS);
}

// Recompute the version 9 CRC after a test edited the payload.
static void reseal_v9(void) {
    put32(IMG + 8, ~crc32_update(UINT32_MAX, IMG + HDR_SIZE, get32(IMG + 12)));
}

// Leaves nothing in RAM that a load could pass off as loaded.
static void scribble_ram(void) {
    memset(&g_seq.store, 0x5a, sizeof(g_seq.store));
    memset(&g_seq.song, 0x5a, sizeof(g_seq.song));
    memset(g_seq.kit_config, 0x5a, sizeof(g_seq.kit_config));
}

// What loading a save of the flat project must leave in RAM: its first `tracks`
// tracks, each clip's 16 steps as its first bar, and the others as at power-up; kit
// steps and settings only when the version had them.
static void check_flat_loaded(unsigned tracks, bool with_kits) {
    static const uint8_t zero[V9_BAR_BYTES];
    unsigned blocks = 0;
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        const pattern_v7_t *p = &flat.patterns[i];
        const location_t *l = &g_seq.store.locations[i];
        CHECK(l->swing == p->swing && strcmp(l->name, p->name) == 0);
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            const track_config_v7_t *tc = &p->tracks[t];
            track_config_t want = {
                .type = t >= 4 && t < 8 ? TRACK_TYPE_DRUM : TRACK_TYPE_SYNTH,
                .midi_channel = t % 16, .drum_note = 36 + t,
                .output_mode = t < NUM_CV_CHANNELS ? OUTPUT_BOTH : OUTPUT_MIDI_ONLY,
                .cv_channel = t < NUM_CV_CHANNELS ? t : 0, .gate_length_pct = 50,
            };
            unsigned length = 16;
            const void *kit = zero;
            step_t steps[16] = {{0}};
            if (t < tracks) {
                want = (track_config_t){
                    .type = tc->type, .midi_channel = tc->midi_channel, .drum_note = tc->drum_note,
                    .output_mode = tc->output_mode, .cv_channel = tc->cv_channel,
                    .gate_length_pct = tc->gate_length_pct, .muted = tc->muted,
                };
                length = p->track_length[t] ? p->track_length[t] : p->length;
                for (uint8_t s = 0; s < 16; s++) {
                    steps[s].note = p->steps[t][s].note;
                    steps[s].velocity = p->steps[t][s].velocity;
                    steps[s].flags = p->steps[t][s].flags;
                }
                if (with_kits && t < KIT_TRACK_SLOTS) kit = p->kit_steps[t];
            }
            CHECK(track_configs_equal(&l->tracks[t], &want));
            const clip_t *clip = &g_seq.store.clips[i][t];
            CHECK(clip->length == length && clip->end == CLIP_END_LOOP && clip->plays == 1 &&
                  clip->target == (i + 1) % MAX_PATTERNS && clip->reserved == 0);
            const uint32_t notes = memcmp(steps, zero, sizeof(steps)) != 0;
            const uint32_t words = memcmp(kit, zero, sizeof(zero)) != 0;
            blocks += notes + words;
            CHECK(clip_bar_mask(&g_seq.store, i, t, CLIP_NOTES) == notes);
            CHECK(clip_bar_mask(&g_seq.store, i, t, CLIP_KIT) == words);
            CHECK(memcmp(clip_bar_steps(&g_seq.store, i, t, 0), steps, sizeof(steps)) == 0);
            CHECK(memcmp(clip_bar_kit(&g_seq.store, i, t, 0), kit, sizeof(zero)) == 0);
        }
    }
    CHECK(clip_pool_free(&g_seq.store) == POOL_BLOCKS - blocks);
    static song_t song;
    memset(&song, 0, sizeof(song));
    song.length = flat.song.length;
    song.end_mode = flat.song.end_mode;
    memcpy(song.name, flat.song.name, sizeof(song.name));
    for (unsigned i = 0; i < song.length; i++) {
        memcpy(song.entries[i].pattern_index, flat.song.entries[i].pattern_index, tracks);
        song.entries[i].repeats = flat.song.entries[i].repeats;
    }
    CHECK(songs_equal(&g_seq.song, &song));
    CHECK(song_canonical(&g_seq.song));     // the rows past it too, after a scribbled RAM
    kit_config_t defaults;
    kit_config_defaults(&defaults);
    for (uint8_t t = 0; t < NUM_TRACKS; t++) {
        const kit_config_t *kit = with_kits && t < tracks ? &flat.kits[t] : &defaults;
        CHECK(memcmp(&g_seq.kit_config[t], kit, sizeof(*kit)) == 0);
    }
}
static void check_migrated(uint8_t version) {
    check_flat_loaded(version >= 7 ? NUM_TRACKS : OLD_TRACKS, version >= 6);
}

// The flat project into RAM, by the way of a version 8 load.
static void fill_project(bool with_kits, unsigned rows) {
    fill_flat_project(&flat, with_kits);
    if (rows > flat.song.length) fill_flat_song(&flat, rows);
    write_dense_image(IMG, &flat, 8);
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
}

static void set_kit_tracks(uint8_t track_a, uint8_t track_b) {
    for (uint8_t pattern = 0; pattern < MAX_PATTERNS; pattern++) {
        for (uint8_t t = 0; t < KIT_TRACK_SLOTS; t++) {
            track_config_t *tc = &g_seq.store.locations[pattern].tracks[t];
            if (t == track_a || t == track_b) tc->type = TRACK_TYPE_KIT;
            else if (tc->type == TRACK_TYPE_KIT) tc->type = TRACK_TYPE_SYNTH;
        }
    }
}

// Clips of many lengths with bars here and there, in both layers and past their
// length, every end, and most of the pool in use.
static void fill_long_clips(void) {
    fill_project(true, MAX_SONG_ENTRIES);
    clip_store_t *store = &g_seq.store;
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            if ((i + t) % 3) clip_clear(store, i, t);
            clip_t *clip = &store->clips[i][t];
            CHECK(clip_set_length(store, i, t, (uint16_t)(1 + (i * 64 + t) * 37 % MAX_CLIP_STEPS)));
            clip->end = (uint8_t)((i + t) % CLIP_END_COUNT);
            clip->plays = (uint8_t)(1 + (i * 5 + t) % CLIP_PLAYS_MAX);
            clip->target = (uint8_t)((i + 3 * t) % MAX_PATTERNS);
            for (uint8_t n = 0; n < (t < 8 ? 6 : 1) && (i + t) % (t < 8 ? 4 : 16) == 0; n++) {
                uint16_t step = (uint16_t)(1 + ((i + 1) * 83 + t * 7 + n * 101) % (MAX_CLIP_STEPS - 1));
                CHECK(clip_set_step(store, i, t, step, (step_t){(uint8_t)t, (uint8_t)(1 + n), 5, 0}));
                if (t < 8) CHECK(clip_set_kit(store, i, t, step, 0x00A41u + n * 0x4000u));
            }
        }
    }
    CHECK(clip_set_step(store, 31, 63, 511, (step_t){127, 127, 15, 0}));
    CHECK(clip_set_step(store, 0, 0, 511, (step_t){1, 1, 1, 0}));
    CHECK(clip_pool_free(store) < POOL_BLOCKS / 2);
}

// ─── Version 9 ─────────────────────────────────────────────────

// A save written here by hand from the design's layout, without the writer's
// constants: the project of patterns_init() but for one location's name and swing,
// a 20-step clip with bars 0 and 1, one kit bar on track 2 and a song of two rows.
static uint8_t golden[STORE_ERASE];
static unsigned write_golden_v9(void) {
    static const uint8_t kit_defaults[15] =
        {36, 38, 45, 47, 50, 37, 39, 42, 46, 49, 51, 80, 110, 127, 3};
    memset(golden, 0xff, sizeof(golden));
    uint8_t *at = golden + 256;
    for (unsigned loc = 0; loc < 32; loc++) {
        for (unsigned t = 0; t < 64; t++) {
            const uint8_t track[7] = {
                t >= 4 && t < 8 ? 1 : 0, (uint8_t)(t % 16), (uint8_t)(36 + t),
                t < 4 ? 2 : 0, t < 4 ? (uint8_t)t : 0, 50, 0,
            };
            memcpy(at, track, 7);
            if (loc == 6 && t == 1) at[0] = 2;      // the kit
            if (loc == 6 && t == 63) { at[1] = 9; at[6] = 1; }
            at += 7;
        }
        *at++ = loc == 6 ? 61 : 50;
        memset(at, 0, 9);
        at[0] = 'P';
        at[1] = (uint8_t)('A' + loc / 8);
        at[2] = (uint8_t)('1' + loc % 8);
        if (loc == 6) memcpy(at, "MY NAME!", 8);
        at += 9;
    }
    for (unsigned loc = 0; loc < 32; loc++) {
        for (unsigned t = 0; t < 64; t++, at += 13) {
            memset(at, 0, 13);
            at[0] = 16;
            at[3] = 1;
            at[4] = (uint8_t)((loc + 1) % 32);
            if (loc == 6 && t == 40) {
                at[0] = 20;
                at[2] = 2;                          // NEXT
                at[3] = 7;
                at[4] = 30;
                at[5] = 3;                          // bars 0 and 1
            }
        }
    }
    memset(at, 0, 32 * 8 * 4);
    at[(6 * 8 + 1) * 4 + 1] = 2;                    // bar 9 of track 2
    at += 32 * 8 * 4;
    memset(at, 0, 384 * 41 + 12);
    // Row 0: every track at location 21 (10101b); 8 of them are 10101 repeated.
    static const uint8_t row0[5] = {0xB5, 0xD6, 0x5A, 0x6B, 0xAD};
    for (unsigned g = 0; g < 8; g++) memcpy(at + g * 5, row0, 5);
    at[40] = 4;
    // Row 1: track 1 at 1, track 2 at 31, track 8 at 16, track 64 at 9.
    at[41] = 0xE1;                                  // 11111 00001, low bits first
    at[42] = 0x03;
    at[45] = 0x80;
    at[41 + 39] = 9 << 3;
    at[41 + 40] = 255;
    at += 384 * 41;
    at[0] = 2;
    at[2] = 1;                                      // STOP
    memcpy(at + 3, "TWO ROWS", 8);
    at += 12;
    for (unsigned t = 0; t < 64; t++, at += 15) memcpy(at, kit_defaults, 15);
    CHECK(at - golden == 59276);
    memset(at, 0, 3 * 64);
    static const uint8_t first[4] = {60, 100, 1, 0}, last[4] = {72, 127, 15, 0};
    memcpy(at, first, 4);                           // step 1
    memcpy(at + 64 + 3 * 4, last, 4);               // step 20
    at[128 + 5 * 4] = 0x05;                         // step 150: AC and BD
    at[128 + 5 * 4 + 2] = 0xC0;                     // RC a flam
    at += 3 * 64;
    memset(golden, 0, 256);
    memcpy(golden, "HTBR", 4);
    golden[4] = 9;
    put32(golden + 12, (uint32_t)(at - golden) - 256);
    golden[16] = 2;
    golden[18] = 1;
    put32(golden + 8, ~crc32_update(UINT32_MAX, golden + 256, (size_t)(at - golden) - 256));
    return (unsigned)(at - golden);
}

static void test_v9_layout_matches_spec(void) {
    no_old_save();
    CHECK(~crc32_update(UINT32_MAX, "123456789", 9) == 0xCBF43926u);
    CHECK(write_golden_v9() == 59276 + 192);
    memcpy(IMG, golden, sizeof(golden));
    scribble_ram();
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    const clip_store_t *s = &g_seq.store;
    CHECK(strcmp(s->locations[6].name, "MY NAME!") == 0 && s->locations[6].swing == 61);
    CHECK(strcmp(s->locations[31].name, "PD8") == 0 && s->locations[31].swing == 50);
    CHECK(s->locations[6].tracks[1].type == TRACK_TYPE_KIT);
    CHECK(s->locations[6].tracks[63].midi_channel == 9 && s->locations[6].tracks[63].muted);
    const clip_t *clip = &s->clips[6][40];
    CHECK(clip->length == 20 && clip->end == CLIP_END_NEXT && clip->plays == 7 && clip->target == 30);
    const step_t a = clip_get_step(s, 6, 40, 0), b = clip_get_step(s, 6, 40, 19);
    CHECK(a.note == 60 && a.velocity == 100 && a.flags == 1 && b.note == 72 && b.velocity == 127 && b.flags == 15);
    CHECK(clip_get_kit(s, 6, 1, 149) == 0x00C00005u);
    CHECK(clip_pool_free(s) == POOL_BLOCKS - 5);        // three bars, two tables
    CHECK(g_seq.song.length == 2 && g_seq.song.end_mode == SONG_END_STOP);
    CHECK(strcmp(g_seq.song.name, "TWO ROWS") == 0 && song_canonical(&g_seq.song));
    const song_entry_t *rows = g_seq.song.entries;
    for (uint8_t t = 0; t < NUM_TRACKS; t++) CHECK(rows[0].pattern_index[t] == 21);
    CHECK(rows[0].repeats == 4 && rows[1].repeats == 255);
    CHECK(rows[1].pattern_index[0] == 1 && rows[1].pattern_index[1] == 31 && rows[1].pattern_index[2] == 0 &&
          rows[1].pattern_index[7] == 16 && rows[1].pattern_index[63] == 9);
    CHECK(g_seq.kit_config[63].note[10] == 51 && g_seq.kit_config[63].flam_pulses == 3);
    CHECK(flash_storage_save());
    CHECK(memcmp(IMG, golden, sizeof(golden)) == 0);
}

static void test_song_row_packing(void) {
    for (unsigned n = 0; n < 200; n++) {
        song_entry_t row = {.repeats = (uint8_t)(n * 7)}, back;
        for (uint8_t t = 0; t < NUM_TRACKS; t++) row.pattern_index[t] = (uint8_t)((n * 11 + t * (n + 3)) % 32);
        uint8_t packed[V9_ROW_BYTES];
        song_row_pack(packed, &row);
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {      // bits 5i to 5i + 4 of the group's 40
            uint64_t group = 0;
            for (uint8_t i = 0; i < 5; i++) group |= (uint64_t)packed[t / 8 * 5 + i] << (8 * i);
            CHECK(((group >> (5 * (t % 8))) & 31) == row.pattern_index[t]);
        }
        CHECK(packed[40] == row.repeats);
        memset(&back, 0x5a, sizeof(back));
        song_row_unpack(&back, packed);
        CHECK(memcmp(&back, &row, sizeof(row)) == 0);
    }
}

static void save_and_reload(void) {
    CHECK(flash_storage_save());
    CHECK(((store_header_t *)IMG)->version == 9);
    ram_take();
    scribble_ram();
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    CHECK(ram_unchanged());
    CHECK(song_canonical(&g_seq.song));
}

static void test_v9_round_trip(void) {
    no_old_save();
    fill_project(true, 5);
    save_and_reload();
    fill_long_clips();
    save_and_reload();
    song_clear();
    save_and_reload();
}

// 384 rows and every block of the pool a bar: the largest save there is.
static void test_v9_largest_save_fits(void) {
    no_old_save();
    fill_project(true, MAX_SONG_ENTRIES);
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            uint32_t words[STEPS_PER_BAR];
            for (uint8_t n = 0; n < STEPS_PER_BAR; n++) words[n] = 0x00017F01u + (uint32_t)(i + t + n) % 100;
            if (t < KIT_TRACK_SLOTS) clip_clear(&g_seq.store, i, t);
            CHECK(clip_set_bar(&g_seq.store, i, t, CLIP_NOTES, 0, words));
        }
    }
    CHECK(clip_pool_free(&g_seq.store) == 0);
    save_and_reload();
    CHECK(get32(IMG + 12) + 256 == 190348 && 190348 <= STORE_ERASE);
}

// Every rule a load checks: the edited save is refused with RAM as it was.
static void test_v9_rejections(void) {
    no_old_save();
    patterns_init();
    set_kit_tracks(1, 4);
    song_clear();
    CHECK(song_append(3, 2));
    CHECK(clip_set_step(&g_seq.store, 0, 0, 2, (step_t){60, 100, 1, 0}));
    CHECK(clip_set_kit(&g_seq.store, 0, 1, 2, 5));
    CHECK(flash_storage_save());
    ram_take();
    memcpy(golden, IMG, sizeof(golden));
    const unsigned clip = V9_CLIPS, song_end = V9_SONG_END, note = V9_BARS + 8, kit = V9_BARS + 64 + 8;
    CHECK(golden[note] == 60 && golden[kit] == 5);
    const struct { unsigned at; uint8_t value; } bad[] = {
        {0, 'X'}, {4, 10}, {5, 1}, {20, 1}, {255, 1},   // magic, version, reserved bytes
        {12, 1}, {15, 1}, {16, 2}, {18, 0},             // payload length, block counts
        {V9_LOCS, 3}, {V9_LOCS + 8 * 7, 2},             // a type; a kit on track 9
        {V9_LOCS + 1, 16}, {V9_LOCS + 2, 128}, {V9_LOCS + 3, 3}, {V9_LOCS + 4, NUM_CV_CHANNELS},
        {V9_LOCS + 5, 9}, {V9_LOCS + 5, 101}, {V9_LOCS + 6, 2},
        {V9_LOCS, TRACK_TYPE_KIT},                      // a third kit track
        {V9_LOCS + 448, 100}, {V9_LOCS + 457, 'X'},     // swing, a name without its end
        {clip, 0}, {clip + 1, 3}, {clip + 2, 3}, {clip + 3, 0}, {clip + 3, 100}, {clip + 4, 32},
        {clip + 5, 0}, {clip + 5, 3}, {clip + 9, 1}, {clip + 12, 0x80},
        {V9_KIT_MASKS + 4, 0}, {V9_KIT_MASKS, 1},
        {V9_SONG + 41, 1}, {V9_SONG + 383 * 41 + 40, 1},    // past the song's rows
        {song_end + 1, 2}, {song_end + 2, 2}, {song_end + 11, 'X'},
        {V9_KITS, 128}, {V9_KITS + 11, 0}, {V9_KITS + 63 * 15 + 14, 13},
        {note, 128}, {note + 1, 128}, {note + 2, 0x11}, {note + 3, 1},
        {kit, 6}, {kit + 3, 1},
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        memcpy(IMG, golden, sizeof(golden));
        CHECK(IMG[bad[i].at] != bad[i].value);
        IMG[bad[i].at] = bad[i].value;
        if (bad[i].at < 12 || bad[i].at > 15) reseal_v9();
        if (flash_storage_is_valid() || flash_storage_load() != FLASH_LOAD_FAILED) {
            fprintf(stderr, "byte %u as %u was accepted\n", bad[i].at, bad[i].value);
            exit(1);
        }
        CHECK(ram_unchanged());
    }
    // Length 513, whose low byte alone is valid, and a song of 385 rows.
    memcpy(IMG, golden, sizeof(golden));
    put16(IMG + clip, 513);
    reseal_v9();
    CHECK(flash_storage_load() == FLASH_LOAD_FAILED);
    memcpy(IMG, golden, sizeof(golden));
    put16(IMG + song_end, 385);
    reseal_v9();
    CHECK(flash_storage_load() == FLASH_LOAD_FAILED);
    // A changed byte with the old CRC.
    memcpy(IMG, golden, sizeof(golden));
    IMG[note] ^= 1;
    CHECK(flash_storage_load() == FLASH_LOAD_FAILED);
    CHECK(ram_unchanged());
    memcpy(IMG, golden, sizeof(golden));
    CHECK(flash_storage_load() == FLASH_LOAD_OK && ram_unchanged());
}

// A sound save whose bars and tables are more than the pool: refused by name, RAM as
// it was. One bar at bar 1 takes two blocks, so 2,048 of them need 4,096.
static void test_v9_past_the_pool_is_refused(void) {
    no_old_save();
    fill_project(false, 5);
    CHECK(flash_storage_save());
    ram_take();
    for (unsigned i = 0; i < MAX_PATTERNS * NUM_TRACKS; i++) put32(IMG + V9_CLIPS + i * V9_CLIP_BYTES + 5, 2);
    memset(IMG + V9_KIT_MASKS, 0, 1024);
    memset(IMG + V9_BARS, 0, 2048 * 64);
    put32(IMG + 12, V9_BARS - 256 + 2048 * 64);
    put16(IMG + 16, 2048);
    put16(IMG + 18, 0);
    reseal_v9();
    CHECK(!flash_storage_is_valid());
    CHECK(flash_storage_load() == FLASH_LOAD_POOL_FULL);
    CHECK(!flash_loaded(FLASH_LOAD_POOL_FULL));
    CHECK(ram_unchanged());
}

// Data in RAM that a load would refuse is not saved, and flash is not touched.
static void test_save_refuses_bad_data(void) {
    patterns_init();
    set_kit_tracks(1, 4);
    song_clear();
    CHECK(song_append(3, 2));
    CHECK(flash_storage_save());
    ram_take();
    const unsigned erases = fake_flash_erases;
    clip_store_t *s = &g_seq.store;
    for (int bad = 0; bad < 14; bad++) {
        switch (bad) {
        case 0: clip_set_kit(s, 3, 1, 2, 1u << 24); break;
        case 1: clip_set_kit(s, 3, 4, 500, 2); break;
        case 2: g_seq.kit_config[1].note[3] = 200; break;
        case 3: g_seq.kit_config[4].vel_normal = 0; break;
        case 4: g_seq.kit_config[1].flam_pulses = 13; break;
        // Kits spread over three tracks, a different one in one location.
        case 5: s->locations[0].tracks[2].type = TRACK_TYPE_KIT; break;
        case 6: s->clips[9][9].length = 0; break;
        case 7: s->clips[9][9].length = 513; break;
        case 8: s->clips[9][9].plays = 0; break;
        case 9: s->clips[9][9].target = 32; break;
        case 10: clip_set_step(s, 31, 63, 511, (step_t){128, 1, 1, 0}); break;
        case 11: clip_set_step(s, 31, 63, 511, (step_t){1, 1, 0x10, 0}); break;
        case 12: g_seq.song.entries[0].pattern_index[63] = 32; break;
        case 13: s->locations[31].swing = 100; break;
        }
        CHECK(!flash_storage_save());
        CHECK(fake_flash_erases == erases);
        ram_restore();
    }
    CHECK(flash_storage_save());
}

// ─── Earlier formats ───────────────────────────────────────────

static uint8_t *old_slot(void) { return fake_flash + OLD_STORE; }

// An eight-track save of a full project loads as check_migrated() says.
static void expect_legacy_load(uint8_t version, unsigned rows) {
    fill_flat_project(&flat, version == 6);
    fill_flat_song(&flat, rows);
    flat.patterns[3].track_length[5] = 0;
    write_legacy_image(version);
    scribble_ram();
    CHECK(flash_storage_is_valid());
    CHECK(flash_storage_load() == FLASH_LOAD_OLD_SAVE);
    check_migrated(version);
}

static void test_legacy_images(void) {
    expect_legacy_load(6, 5);
    expect_legacy_load(6, 256);
    ram_take();
    old_slot()[V6_KIT_OFFSET] ^= 1;
    CHECK(!flash_storage_load());
    expect_legacy_load(V5_VERSION, 5);
    // A flipped byte fails the v5 checksum.
    old_slot()[PAT_OFFSET + 3 * sizeof(pattern_v5_t)] ^= 1;
    ram_take();
    CHECK(!flash_storage_is_valid());
    CHECK(!flash_storage_load());
    CHECK(ram_unchanged());
    // A v4 image has no checksum: any checksum field loads.
    expect_legacy_load(LEGACY_VERSION, 5);
    ((store_header_t *)old_slot())->checksum = 0x12345678u;
    CHECK(flash_storage_load() == FLASH_LOAD_OLD_SAVE);
    // A song past the limit, a location out of range, a kit type: not valid there.
    old_song_t *song = (old_song_t *)(old_slot() + V5_SONG_OFFSET);
    song->length = OLD_SONG_ENTRIES + 1;
    CHECK(!flash_storage_load());
    song->length = 1;
    CHECK(flash_storage_load());
    song->entries[0].pattern_index[0] = MAX_PATTERNS;
    CHECK(!flash_storage_load());
    song->entries[0].pattern_index[0] = 0;
    flat.patterns[2].tracks[1].type = TRACK_TYPE_KIT;
    write_legacy_image(V5_VERSION);
    CHECK(!flash_storage_is_valid());
}

// Version 7 and 8 saves of a full song, a clip of the location's length and one with
// hidden steps. The next save is a version 9 one.
static void test_v7_and_v8_host_images_migrate(void) {
    no_old_save();
    for (uint8_t version = 7; version <= 8; version++) {
        fill_fixture_project(&flat, version);
        write_dense_image(IMG, &flat, version);
        scribble_ram();
        CHECK(flash_storage_is_valid());
        CHECK(flash_storage_load() == FLASH_LOAD_OK);
        check_migrated(version);
        CHECK(pattern_get_track_length(3, 5) == flat.patterns[3].length);
        CHECK(pattern_get_track_length(2, 0) == 12);
        CHECK(clip_get_step(&g_seq.store, 2, 0, 15).velocity == flat.patterns[2].steps[0][15].velocity);
        CHECK(((store_header_t *)IMG)->version == version);     // the load wrote nothing
        save_and_reload();
    }
    // Old rows left past a shorter version 7 song, and in the padding of a version 8
    // row, stay behind.
    fill_flat_project(&flat, true);
    fill_flat_song(&flat, 200);
    write_dense_image(IMG, &flat, 7);
    memset(IMG + SONG_OFFSET + 200 * 65, 0x0B, 56 * 65);
    reseal_golden(7);
    scribble_ram();
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    check_migrated(7);
    write_dense_image(IMG, &flat, 8);
    IMG[SONG_OFFSET + 3 * 68 + 66] = 7;
    memset(IMG + SONG_OFFSET + 200 * 68, 0x0B, 184 * 68);
    reseal_golden(8);
    scribble_ram();
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    check_migrated(8);
}

static void test_damaged_v7_and_v8_are_no_save(void) {
    no_old_save();
    fill_project(true, 256);
    ram_take();
    const bool short_enums = sizeof(song_end_mode_t) == 1;
    uint8_t *song = IMG + SONG_OFFSET;
    pattern_v7_t *patterns = (pattern_v7_t *)(IMG + PAT_OFFSET);
    for (uint8_t version = 7; version <= 8; version++) {
        const bool v8 = version == 8;
        const unsigned row = v8 ? 68 : 65, trailer = v8 ? 26112 : 16640;
        kit_config_t *kits = (kit_config_t *)(IMG + (v8 ? V8_GOLDEN_KITS : V7_GOLDEN_KITS));
        for (int bad = 0; bad < 15; bad++) {
            write_dense_image(IMG, &flat, version);
            switch (bad) {
            case 0: song[trailer] = 0x81; song[trailer + 1] = 1; break;             // 385 rows
            case 1: song[255 * row + 63] = MAX_PATTERNS; break;
            case 2: song[trailer + (short_enums ? 2 : 4)] = 2; break;               // the end mode
            case 3: song[trailer + (short_enums ? 11 : 16)] = 'X'; break;           // name[8]
            case 4: patterns[3].kit_steps[1][2] = 1u << 24; break;
            case 5: patterns[3].kit_steps[4][0] = 2; break;
            case 6: kits[1].note[3] = 200; break;
            case 7: kits[4].vel_normal = 0; break;
            case 8: kits[1].flam_pulses = 13; break;
            case 9: patterns[0].tracks[2].type = TRACK_TYPE_KIT; break;             // a third kit
            case 10: patterns[9].steps[63][15].note = 128; break;
            case 11: patterns[9].length = 0; break;
            case 12: song[100 * row + 7] ^= 1; break;                               // not resealed
            case 13: ((uint8_t *)kits)[20] ^= 1; break;                             // nor this
            case 14: ((store_header_t *)IMG)->version = 10; break;
            }
            if (bad <= 11) reseal_golden(version);
            CHECK(!flash_storage_is_valid());
            CHECK(flash_storage_load() == FLASH_LOAD_FAILED);
            CHECK(ram_unchanged());
        }
    }
    // Next to an eight-track save, a damaged one gives the eight-track one.
    write_legacy_image(6);
    write_dense_image(IMG, &flat, 7);
    song[3] ^= 1;
    scribble_ram();
    CHECK(flash_storage_load() == FLASH_LOAD_OLD_SAVE);
    check_migrated(6);
}

// Steps in every clip and kit words on tracks 1-8 come to 2,304 bars, which those
// versions could hold and the pool cannot. With 2,048 the save loads.
static void test_v7_and_v8_past_the_pool_are_refused(void) {
    no_old_save();
    fill_project(false, 5);
    ram_take();
    for (uint8_t version = 7; version <= 8; version++) {
        fill_flat_project(&flat, true);
        unsigned bars = MAX_PATTERNS * (FLAT_TRACKS_WITH_STEPS + KIT_TRACK_SLOTS);
        for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
            for (uint8_t t = FLAT_TRACKS_WITH_STEPS; t < NUM_TRACKS && bars < 2049; t++, bars++) {
                flat.patterns[i].steps[t][15].note = 1;     // off and hidden: stored
            }
        }
        CHECK(bars == 2049);
        write_dense_image(IMG, &flat, version);
        CHECK(!flash_storage_is_valid());
        CHECK(flash_storage_load() == FLASH_LOAD_POOL_FULL);
        CHECK(ram_unchanged());
        memset(flat.patterns[0].steps[0], 0, sizeof(flat.patterns[0].steps[0]));
        write_dense_image(IMG, &flat, version);
        CHECK(flash_storage_load() == FLASH_LOAD_OK);
        check_migrated(version);
        CHECK(clip_pool_free(&g_seq.store) == 0);
        ram_restore();
    }
}

// A load stopped in the middle of a longer song: Continue starts the loaded
// song from its first row instead of refusing a position past its end.
static void test_continue_after_loading_a_shorter_song(void) {
    no_old_save();
    fill_project(false, 100);
    CHECK(flash_storage_save());
    while (song_append(0, 1)) {}
    transport_set_mode(PLAY_MODE_SONG);
    uint32_t lock = seq_lock();
    g_seq.transport.song_position = 300;
    g_seq.transport.song_repeat_count = 9;
    seq_unlock(lock);
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    CHECK(g_seq.song.length == 100);
    CHECK(g_seq.transport.song_position == 0);
    CHECK(g_seq.transport.song_repeat_count == g_seq.song.entries[0].repeats);
    CHECK(memcmp((const void *)g_seq.transport.current_pattern, g_seq.song.entries[0].pattern_index, NUM_TRACKS) == 0);
    transport_continue();
    CHECK(g_seq.transport.state == TRANSPORT_PLAYING);
    transport_stop();
    // In Pattern mode only the song position is cleared.
    transport_set_mode(PLAY_MODE_PATTERN);
    lock = seq_lock();
    g_seq.transport.song_position = 300;
    seq_unlock(lock);
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    CHECK(g_seq.transport.song_position == 0 && g_seq.transport.song_repeat_count == 0);
}

// ─── Files saved by earlier firmware ────────────────────────────
// test/fixtures (see its README): the RP2040's layout, one-byte enums.
// ─── Files saved by earlier firmware ────────────────────────────
// test/fixtures (see its README): the RP2040's layout, one-byte enums.
static size_t read_fixture(const char *name, uint8_t *to, size_t size) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", FIXTURE_DIR, name);
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    size_t n = fread(to, 1, size, file);
    CHECK(fgetc(file) == EOF);
    fclose(file);
    return n;
}

static void test_fixtures_v4_to_v8_load(void) {
    if (sizeof(song_end_mode_t) != 1) {
        printf("fixtures skipped: this build has four-byte enums\n");
        return;
    }
    static const char *const names[] = { "v4.bin", "v5.bin", "v6.bin", "v7-arm.bin", "v8-arm.bin" };
    for (uint8_t version = 4; version <= 8; version++) {
        memset(IMG, 0xff, STORE_ERASE);
        no_old_save();
        bool dense = version >= 7;
        CHECK(read_fixture(names[version - 4], dense ? IMG : old_slot(),
                           dense ? STORE_ERASE : OLD_BYTES) > 0);
        fill_fixture_project(&flat, version);
        scribble_ram();
        CHECK(flash_storage_load() == (dense ? FLASH_LOAD_OK : FLASH_LOAD_OLD_SAVE));
        check_migrated(version);
        save_and_reload();
    }
}

// ─── A current slot with no valid save, next to an old save ────
// A save cut short leaves the current slot looking exactly like one that was
// never written, so the two cannot be told apart. Whenever the current slot
// holds no valid save the load gives the eight-track one, and its result says
// which save it gave.
static void test_load_falls_back_on_the_old_save(void) {
    fill_project(true, 5);
    ram_take();
    fake_flash_programs = 0;
    CHECK(flash_storage_save());
    unsigned calls = fake_flash_programs;
    write_legacy_image(6);                  // the old save; the current slot is blank again

    // Never saved in the current format.
    scribble_ram();
    CHECK(flash_storage_load() == FLASH_LOAD_OLD_SAVE);
    check_migrated(6);

    // A save cut short with only its header missing.
    ram_restore();
    fake_flash_programs = 0;
    fake_flash_program_limit = calls - 1;
    CHECK(!flash_storage_save());
    fake_flash_program_limit = UINT32_MAX;
    CHECK(((store_header_t *)IMG)->magic != MAGIC);
    scribble_ram();
    CHECK(flash_storage_is_valid());
    CHECK(flash_storage_load() == FLASH_LOAD_OLD_SAVE);
    check_migrated(6);

    // The header landed, part of the payload did not. The save must not pass
    // for done because an old save is there.
    ram_restore();
    fake_flash_programs = 0;
    fake_flash_program_skip = 0;
    CHECK(!flash_storage_save());
    fake_flash_program_skip = UINT32_MAX;
    CHECK(((store_header_t *)IMG)->magic == MAGIC);
    scribble_ram();
    CHECK(flash_storage_load() == FLASH_LOAD_OLD_SAVE);
    check_migrated(6);

    // A valid current save wins over the old one.
    ram_restore();
    CHECK(flash_storage_save());
    scribble_ram();
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    CHECK(ram_unchanged());

    // Neither is valid: nothing is loaded.
    IMG[V9_LOCS] ^= 1;
    old_slot()[V6_KIT_OFFSET] ^= 1;
    CHECK(!flash_storage_is_valid());
    CHECK(flash_storage_load() == FLASH_LOAD_FAILED);
    CHECK(ram_unchanged());
}

// ─── The wire during a save and a load ─────────────────────────
// Both start only once MIDI output is idle: every seq_lock section taken from then on
// finds nothing pending (for the save, the fake's flash_range_erase asserts it too).
// And a save, which programs flash straight from RAM, leaves RAM as it was.
static unsigned seq_sections_midi_pending;

static void watch_lock(spin_lock_t *lock) {
    fake_uart_writable = true;              // the wire frees up while the caller waits
    if (lock == spin_lock_instance(g_seq.spinlock_num) && fake_uart_tx_irq) seq_sections_midi_pending++;
}

// Watches the locks, with a Note On still queued behind a busy wire.
static void watch(void) {
    seq_sections_midi_pending = 0;
    fake_before_lock = NULL;
    fake_uart_writable = false;
    midi_send_note_on(0, 60, 100);
    CHECK(fake_uart_tx_irq);
    fake_before_lock = watch_lock;
}

static void test_storage_waits_for_the_wire(void) {
    no_old_save();
    fill_project(true, 5);
    ram_take();
    watch();
    CHECK(flash_storage_save());
    CHECK(ram_unchanged());
    CHECK(seq_sections_midi_pending == 0);
    watch();
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    CHECK(seq_sections_midi_pending == 0);
    CHECK(ram_unchanged());
    write_legacy_image(6);
    watch();
    CHECK(flash_storage_load() == FLASH_LOAD_OLD_SAVE);
    CHECK(seq_sections_midi_pending == 0);
    fake_before_lock = NULL;
    check_migrated(6);
}

// Power lost during a save: after any number of the program calls a whole save
// makes, down to the header alone missing, there is no save and a load leaves
// RAM alone.
static void test_save_cut_short_is_no_save(void) {
    no_old_save();
    fake_flash_programs = 0;
    CHECK(flash_storage_save());
    unsigned calls = fake_flash_programs;
    CHECK(calls >= 59276 / 256);
    ram_take();
    for (unsigned done = 0; done < calls; done += done < 3 || done + 8 > calls ? 1 : 7) {
        fake_flash_programs = 0;
        fake_flash_program_limit = done;
        CHECK(!flash_storage_save());
        CHECK(!flash_storage_is_valid());
        CHECK(!flash_storage_load());
        CHECK(ram_unchanged());
    }
    // Over a version 7 save: the save erased the slot first.
    fill_flat_project(&flat, true);
    write_dense_image(IMG, &flat, 7);
    CHECK(flash_storage_load() == FLASH_LOAD_OK);
    fake_flash_programs = 0;
    fake_flash_program_limit = 2;
    CHECK(!flash_storage_save());
    CHECK(flash_storage_load() == FLASH_LOAD_FAILED);
    fake_flash_program_limit = UINT32_MAX;
    CHECK(flash_storage_save());
}

// Core 1's timer ISR clears a MIDI overflow with a panic even while stopped.
// Here that happens after the save's first drain, before Core 1 is parked.
static void core1_panics_before_lockout(void) {
    sequencer_panic();
}

int main(void) {
    seq_lock_init();
    midi_init();
    g_seq.transport.bpm = DEFAULT_BPM;
    patterns_init();
    sequencer_init();
    pattern_set_step(7, 2, 0, 72, 110, STEP_FLAG_ACTIVE);
    CHECK(song_append(7, 2));
    CHECK(!flash_storage_is_valid());
    CHECK(flash_storage_save());
    CHECK(fake_flash_last_program_offset == STORE_OFFSET);      // the header page
    CHECK(flash_storage_is_valid());
    clip_clear(&g_seq.store, 7, 2);
    song_clear();
    CHECK(flash_storage_load());
    CHECK(clip_get_step(&g_seq.store, 7, 2, 0).note == 72);
    CHECK(g_seq.song.length == 1);
    CHECK(g_seq.song.entries[0].pattern_index[2] == 7);

    transport_start();
    unsigned erases = fake_flash_erases;
    CHECK(!flash_storage_save());
    CHECK(fake_flash_erases == erases);
    CHECK(!flash_storage_load());
    transport_stop();

    test_save_cut_short_is_no_save();

    // MIDI queued by Core 1 just before the lockout is sent before the erase.
    fake_before_lockout = core1_panics_before_lockout;
    CHECK(flash_storage_save());
    fake_before_lockout = NULL;
    test_save_resyncs_panel_input();
    test_load_resyncs_panel_input();
    test_v9_layout_matches_spec();
    test_song_row_packing();
    test_v9_round_trip();
    test_v9_largest_save_fits();
    test_v9_rejections();
    test_v9_past_the_pool_is_refused();
    test_save_refuses_bad_data();
    test_legacy_images();
    test_v7_and_v8_host_images_migrate();
    test_damaged_v7_and_v8_are_no_save();
    test_v7_and_v8_past_the_pool_are_refused();
    test_fixtures_v4_to_v8_load();
    test_continue_after_loading_a_shorter_song();
    test_load_falls_back_on_the_old_save();
    test_storage_waits_for_the_wire();
    puts("PASS storage: playback guard, interrupted save, late MIDI before erase, resync after "
         "save and load, version 9 layout, round trip, largest save and rejections, versions 4 to 8 "
         "migrated, full pool refused, Continue after a load, fallback on the old save");
    return 0;
}
