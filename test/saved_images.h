#ifndef SAVED_IMAGES_H
#define SAVED_IMAGES_H

// Saves of formats 4 to 8 written byte by byte, as the firmwares that made them
// did, from a project held in plain arrays: 16 steps of both kinds for every
// track at every location. Include after ../src/flash_storage.c, whose record
// types and offsets it uses.
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "kit.h"

typedef struct {
    pattern_t    patterns[MAX_PATTERNS];
    song_t       song;
    kit_config_t kits[NUM_TRACKS];
} flat_project_t;

// Where a format 7 save put its song and its kits.
#define V7_GOLDEN_SONG_BYTES (sizeof(song_end_mode_t) == 1 ? 16652u : 16660u)
#define V7_GOLDEN_KITS (sizeof(song_end_mode_t) == 1 ? 148736u : 167168u)
// Format 8 kept the patterns and moved the kits past a song of 384 rows of 68.
#define V8_GOLDEN_SONG_BYTES (sizeof(song_end_mode_t) == 1 ? 26124u : 26132u)
#define V8_GOLDEN_KITS (sizeof(song_end_mode_t) == 1 ? 158208u : 176640u)

// Tracks from here on have no steps in fill_flat_project(): with both layers of
// tracks 1-8 a project of all 64 tracks would hold 2,304 bars.
#define FLAT_TRACKS_WITH_STEPS 48

// A project in which the saved fields vary with the location, the track and
// the step, and stay off the values pattern_init, song_clear and
// kit_config_defaults give: a save or a load that drops or moves one shows.
// More than eight tracks are filled, so what an eight-track save cannot hold
// shows too. With kits, tracks 1 and 4 are kits in every location. Lengths run
// from 1 to 15 with all 16 steps set, so every clip has hidden steps.
static void fill_flat_project(flat_project_t *f, bool with_kits) {
    memset(f, 0, sizeof(*f));
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        pattern_t *p = &f->patterns[i];
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            track_config_t *tc = &p->tracks[t];
            bool kit = with_kits && (t == 1 || t == 4);
            tc->type = kit ? TRACK_TYPE_KIT : (i + t) % 2 ? TRACK_TYPE_DRUM : TRACK_TYPE_SYNTH;
            tc->midi_channel = (uint8_t)((t + 1 + i % 15) % 16);
            tc->drum_note = (uint8_t)((36 + t + 1 + i) % 128);
            tc->output_mode = t < NUM_CV_CHANNELS ? (i % 2 ? OUTPUT_MIDI_ONLY : OUTPUT_CV_GATE)
                                                  : (i % 2 ? OUTPUT_CV_GATE : OUTPUT_BOTH);
            tc->cv_channel = t < NUM_CV_CHANNELS ? (uint8_t)((t + 1 + i % 3) % NUM_CV_CHANNELS)
                                                 : (uint8_t)(1 + (t + i) % 3);
            tc->gate_length_pct = (uint8_t)(10 + (t * 7 + i) % 40);
            tc->muted = (t + i) % 2 == 0;
            p->track_length[t] = (uint8_t)(1 + (t + i) % 15);
            for (uint8_t s = 0; s < 16; s++) {
                if (t < FLAT_TRACKS_WITH_STEPS) {
                    p->steps[t][s].note = (uint8_t)((i + t + s) % 128);
                    p->steps[t][s].velocity = (uint8_t)(1 + (i + 3 * t + s) % 127);
                    p->steps[t][s].flags = (uint8_t)(1 + (i + t + s) % 15);
                }
                if (t >= KIT_TRACK_SLOTS) continue;
                p->kit_steps[t][s] = kit_set(kit_set(0, KIT_LANE_AC, (i + s) % 2),
                                             (uint8_t)(1 + (t + s) % KIT_VOICES), (uint8_t)(1 + (i + t) % 3));
            }
        }
        p->length = (uint8_t)(1 + i % 15);
        p->swing = (uint8_t)(51 + i);
        memcpy(p->name, "LOC-00..", sizeof(p->name));
        p->name[4] = (char)('0' + i / 10);
        p->name[5] = (char)('0' + i % 10);
    }
    f->song.length = 5;
    for (uint8_t entry = 0; entry < 5; entry++) {
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            f->song.entries[entry].pattern_index[t] = (uint8_t)((entry * 7 + t + 1) % MAX_PATTERNS);
        }
        f->song.entries[entry].repeats = (uint8_t)(2 + entry);
    }
    f->song.end_mode = SONG_END_STOP;
    memcpy(f->song.name, "SONGNAME", sizeof(f->song.name));
    for (uint8_t t = 0; t < NUM_TRACKS; t++) {
        kit_config_t *c = &f->kits[t];
        for (uint8_t voice = 0; voice < KIT_VOICES; voice++) c->note[voice] = (uint8_t)(20 + t + voice);
        c->vel_normal = (uint8_t)(30 + t);
        c->vel_accent = (uint8_t)(31 + t);
        c->vel_max = (uint8_t)(32 + t);
        c->flam_pulses = (uint8_t)(KIT_FLAM_MIN + t % KIT_FLAM_MAX);
    }
}

// Grows the song to `rows` rows, each with its own locations and repeats.
static void fill_flat_song(flat_project_t *f, unsigned rows) {
    for (unsigned entry = f->song.length; entry < rows; entry++) {
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            f->song.entries[entry].pattern_index[t] = (uint8_t)((entry * 5 + t * 3 + 1) % MAX_PATTERNS);
        }
        f->song.entries[entry].repeats = (uint8_t)(1 + entry % 255);
    }
    f->song.length = (uint16_t)rows;
}

// The project the files in test/fixtures hold.
static void fill_fixture_project(flat_project_t *f, uint8_t version) {
    fill_flat_project(f, version >= 6);
    fill_flat_song(f, version == 8 ? 384 : 256);
    f->patterns[3].track_length[5] = 0;     // "the location's length"
    f->patterns[2].track_length[0] = 12;    // steps 13-16 hidden
}

static void put_header(uint8_t *slot, uint8_t version, uint32_t checksum) {
    store_header_t *header = (store_header_t *)slot;
    memset(header, 0xff, sizeof(*header));
    header->magic = MAGIC;
    header->version = version;
    header->checksum = checksum;
}

// A song record: rows of `tracks` locations and repeats, `stride` bytes apart,
// then at `trailer` the length, the end mode (one byte on the device, four on
// the host) and the name.
static void put_song(uint8_t *at, size_t bytes, const song_t *song, unsigned tracks,
                     size_t stride, size_t trailer) {
    memset(at, 0, bytes);
    for (unsigned i = 0; i < song->length; i++) {
        memcpy(at + i * stride, song->entries[i].pattern_index, tracks);
        at[i * stride + tracks] = song->entries[i].repeats;
    }
    const bool short_enums = sizeof(song_end_mode_t) == 1;
    at[trailer] = (uint8_t)song->length;
    at[trailer + 1] = (uint8_t)(song->length >> 8);
    at[trailer + (short_enums ? 2 : 4)] = (uint8_t)song->end_mode;
    memcpy(at + trailer + (short_enums ? 3 : 8), song->name, 9);
}

// Version 4, 5 or 6, into the eight-track slot's 128 KiB.
static void write_eight_track_image(uint8_t *old, const flat_project_t *f, uint8_t version) {
    memset(old, 0xff, 128u * 1024);
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        const pattern_t *p = &f->patterns[i];
        pattern_v6_t record;
        memset(&record, 0, sizeof(record));
        memcpy(record.steps, p->steps, sizeof(record.steps));
        memcpy(record.tracks, p->tracks, sizeof(record.tracks));
        memcpy(record.track_length, p->track_length, sizeof(record.track_length));
        memcpy(record.name, p->name, sizeof(record.name));
        record.swing = p->swing;
        record.length = p->length;
        memcpy(record.kit_steps, p->kit_steps, sizeof(record.kit_steps));
        size_t stride = version == 6 ? sizeof(record) : sizeof(pattern_v5_t);
        memcpy(old + PAT_OFFSET + i * stride, &record, stride);
    }
    const size_t song_bytes = sizeof(song_end_mode_t) == 1 ? 2316 : 2324;
    uint8_t *song = old + (version == 6 ? V6_SONG_OFFSET : V5_SONG_OFFSET);
    put_song(song, song_bytes, &f->song, OLD_TRACKS, 9, 2304);
    uint32_t crc = UINT32_MAX;
    if (version == 5) crc = payload_checksum_v5(old + PAT_OFFSET, song);
    if (version == 6) {
        const size_t bytes = OLD_TRACKS * sizeof(kit_config_t);
        memcpy(old + V6_KIT_OFFSET, f->kits, bytes);
        crc = crc32_update(UINT32_MAX, old + PAT_OFFSET, V6_PAT_BYTES);
        crc = crc32_update(crc, song, song_bytes);
        crc = ~crc32_update(crc, old + V6_KIT_OFFSET, bytes);
    }
    put_header(old, version, crc);
}

static uint32_t golden_checksum(const uint8_t *img, size_t song_bytes, size_t kits) {
    uint32_t crc = crc32_update(UINT32_MAX, img + PAT_OFFSET, PAT_BYTES);
    crc = crc32_update(crc, img + SONG_OFFSET, song_bytes);
    return ~crc32_update(crc, img + kits, KIT_BYTES);
}

// Version 7 or 8, into the 64-track slot: patterns, song and kits at the
// offsets those firmwares used, not from the song types the loader reads.
static void write_dense_image(uint8_t *img, const flat_project_t *f, uint8_t version) {
    const bool v8 = version == 8;
    const size_t song_bytes = v8 ? V8_GOLDEN_SONG_BYTES : V7_GOLDEN_SONG_BYTES;
    const size_t kits = v8 ? V8_GOLDEN_KITS : V7_GOLDEN_KITS;
    memset(img, 0xff, STORE_ERASE);
    memcpy(img + PAT_OFFSET, f->patterns, PAT_BYTES);
    put_song(img + SONG_OFFSET, song_bytes, &f->song, NUM_TRACKS, v8 ? 68 : 65, v8 ? 26112 : 16640);
    memcpy(img + kits, f->kits, KIT_BYTES);
    put_header(img, version, golden_checksum(img, song_bytes, kits));
}

#endif
