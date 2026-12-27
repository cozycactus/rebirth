#ifndef MOCK_HARDWARE
#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico/multicore.h"
#endif

#include <string.h>
#include "sequencer.h"
#include "flash_storage.h"
#include "panel_input.h"
#include "mcp23017.h"
#include "encoder.h"
#include "kit.h"
#include <stddef.h>

// ─── Flash layout ──────────────────────────────────────────────
//
// The current save lives immediately before the MIDI Song slot. A new save
// leaves the last 128 KiB intact so the original eight-track firmware can still
// read it.
//
// A load takes a version 9 save when the slot holds a valid one, else a version 8
// or version 7 one, else the eight-track save. A save cut short by a power loss
// leaves its slot looking exactly like one that was never written, so "no valid
// save in the slot" is one case, whatever the reason, and the load's result says
// which save it gave.
#define FLASH_PAGE      256u
#define STORE_OFFSET    0x000b0000u
#define STORE_RESERVED  0x00030000u
#define STORE_ERASE     STORE_RESERVED
#define OLD_STORE       0x001e0000u
#define OLD_TRACKS      8

#define PAGE_ROUND(n)   (((n) + FLASH_PAGE - 1u) & ~(FLASH_PAGE - 1u))
#define HDR_SIZE        FLASH_PAGE

// ─── Version 9 ─────────────────────────────────────────────────
// Defined byte by byte, little-endian, the same on the board, in the host tests and
// in the simulator (ARCHITECTURE.md, "Storage"). The header page is programmed
// last; what follows it is the payload, which the header's CRC covers.
#define V9_TRACK_BYTES  7u                  // type, channel, drum note, output, CV, gate, muted
#define V9_NAME_BYTES   9u
#define V9_LOC_BYTES    (NUM_TRACKS * V9_TRACK_BYTES + 1u + V9_NAME_BYTES)  // + swing, name
#define V9_CLIP_BYTES   13u                 // u16 length, end, plays, target, u32 bars, u32 0
#define V9_ROW_BYTES    41u                 // 64 locations of 5 bits, repeats
#define V9_KIT_BYTES    (KIT_VOICES + 4u)   // notes, normal, accent, max, flam
#define V9_BAR_BYTES    64u

#define V9_LOCS         HDR_SIZE
#define V9_CLIPS        (V9_LOCS + MAX_PATTERNS * V9_LOC_BYTES)
#define V9_KIT_MASKS    (V9_CLIPS + MAX_PATTERNS * NUM_TRACKS * V9_CLIP_BYTES)
#define V9_SONG         (V9_KIT_MASKS + MAX_PATTERNS * KIT_TRACK_SLOTS * 4u)
#define V9_SONG_END     (V9_SONG + MAX_SONG_ENTRIES * V9_ROW_BYTES)     // u16 length, end mode, name
#define V9_KITS         (V9_SONG_END + 3u + V9_NAME_BYTES)
#define V9_BARS         (V9_KITS + NUM_TRACKS * V9_KIT_BYTES)

_Static_assert(MAX_PATTERNS == 32, "a packed location is 5 bits");
_Static_assert(V9_ROW_BYTES == NUM_TRACKS * 5 / 8 + 1, "a packed row");
_Static_assert(V9_BARS == 59276, "the fixed part of a version 9 save");
_Static_assert(V9_BARS + POOL_BLOCKS * V9_BAR_BYTES <= STORE_RESERVED,
               "the largest save fits its flash slot");

// ─── Earlier versions ──────────────────────────────────────────

// On-flash records of earlier formats, frozen: nothing here follows the live
// types. Their enums keep the size the ABI that wrote them gives an enum: one
// byte on the device (-fshort-enums), four on the host and in the simulator.
typedef struct {
    uint8_t note, velocity, flags;
} step_v3_t;
typedef struct {
    track_type_t  type;
    uint8_t       midi_channel, drum_note;
    output_mode_t output_mode;
    uint8_t       cv_channel, gate_length_pct;
    bool          muted;
} track_config_v7_t;
#define OLD_STEPS 16                    // steps of a clip in formats 4-8

// The eight-track firmware's, including its ABI padding.
typedef struct {
    step_v3_t steps[OLD_TRACKS][OLD_STEPS];
    track_config_v7_t tracks[OLD_TRACKS];
    uint8_t length, track_length[OLD_TRACKS], swing;
    char name[9];
} pattern_v5_t;
typedef struct {
    step_v3_t steps[OLD_TRACKS][OLD_STEPS];
    track_config_v7_t tracks[OLD_TRACKS];
    uint8_t length, track_length[OLD_TRACKS], swing;
    char name[9];
    uint32_t kit_steps[OLD_TRACKS][OLD_STEPS];
} pattern_v6_t;
// The song records of formats 4-7 held 256 rows, whatever the live song holds.
#define OLD_SONG_ENTRIES 256
typedef struct {
    struct { uint8_t pattern_index[OLD_TRACKS], repeats; } entries[OLD_SONG_ENTRIES];
    uint16_t length;
    song_end_mode_t end_mode;
    char name[9];
} old_song_t;
typedef struct {
    uint8_t pattern_index[NUM_TRACKS];
    uint8_t repeats;
} song_entry_v7_t;
typedef struct {
    song_entry_v7_t entries[OLD_SONG_ENTRIES];
    uint16_t length;
    song_end_mode_t end_mode;
    char name[9];
} song_v7_t;
// Format 8: 384 rows of 68 bytes.
#define V8_SONG_ENTRIES 384
typedef struct {
    struct { uint8_t pattern_index[NUM_TRACKS], repeats, _pad[3]; } entries[V8_SONG_ENTRIES];
    uint16_t length;
    song_end_mode_t end_mode;
    char name[9];
} song_v8_t;
// The locations of formats 7 and 8.
typedef struct {
    step_v3_t         steps[NUM_TRACKS][OLD_STEPS];
    track_config_v7_t tracks[NUM_TRACKS];
    uint8_t           length, track_length[NUM_TRACKS], swing;
    char              name[9];
    uint32_t          kit_steps[KIT_TRACK_SLOTS][OLD_STEPS];
} pattern_v7_t;

#define SHORT_ENUMS (sizeof(song_end_mode_t) == 1)
_Static_assert(sizeof(old_song_t) == (SHORT_ENUMS ? 2316 : 2324), "legacy song ABI");
_Static_assert(sizeof(((old_song_t *)0)->entries[0]) == 9, "legacy song row");
_Static_assert(offsetof(old_song_t, length) == 2304, "legacy song ABI");
_Static_assert(offsetof(old_song_t, end_mode) == (SHORT_ENUMS ? 2306 : 2308), "legacy song ABI");
_Static_assert(offsetof(old_song_t, name) == (SHORT_ENUMS ? 2307 : 2312), "legacy song ABI");
_Static_assert(offsetof(song_entry_v7_t, repeats) == 64, "v7 song row");
_Static_assert(sizeof(song_entry_v7_t) == 65, "v7 song row");
_Static_assert(sizeof(song_v7_t) == (SHORT_ENUMS ? 16652 : 16660), "v7 song ABI");
_Static_assert(offsetof(song_v7_t, length) == 16640, "v7 song ABI");
_Static_assert(offsetof(song_v7_t, end_mode) == (SHORT_ENUMS ? 16642 : 16644), "v7 song ABI");
_Static_assert(offsetof(song_v7_t, name) == (SHORT_ENUMS ? 16643 : 16648), "v7 song ABI");
_Static_assert(sizeof(step_v3_t) == 3, "legacy step");
_Static_assert(sizeof(track_config_v7_t) == (SHORT_ENUMS ? 7 : 16), "legacy track settings");
_Static_assert(offsetof(track_config_v7_t, muted) == (SHORT_ENUMS ? 6 : 14), "legacy track settings");
#if defined(__arm__)
_Static_assert(SHORT_ENUMS, "the device's saves have one-byte enums");
#endif
_Static_assert(!SHORT_ENUMS || sizeof(pattern_v5_t) == 459, "legacy pattern ABI");
_Static_assert(!SHORT_ENUMS || sizeof(pattern_v6_t) == 972, "legacy pattern ABI");
_Static_assert(sizeof(pattern_v7_t) == (SHORT_ENUMS ? 4108 : 4684), "v7 pattern ABI");
_Static_assert(sizeof(song_v8_t) == (SHORT_ENUMS ? 26124 : 26132), "v8 song ABI");

// Where versions 7 and 8 put their records.
#define PAT_OFFSET      HDR_SIZE
#define PAT_BYTES       (sizeof(pattern_v7_t) * MAX_PATTERNS)
#define SONG_OFFSET     (PAT_OFFSET + PAGE_ROUND(PAT_BYTES))
#define V8_KIT_OFFSET   (SONG_OFFSET + PAGE_ROUND(sizeof(song_v8_t)))
#define V7_KIT_OFFSET   (SONG_OFFSET + PAGE_ROUND(sizeof(song_v7_t)))
#define KIT_BYTES       (sizeof(kit_config_t) * NUM_TRACKS)
_Static_assert(sizeof(kit_config_t) == 15, "kit settings of versions 6 to 8");
_Static_assert(V7_KIT_OFFSET == (SHORT_ENUMS ? 148736u : 167168u), "v7 kit offset");
_Static_assert(V8_KIT_OFFSET == (SHORT_ENUMS ? 158208u : 176640u), "v8 kit offset");
_Static_assert(V8_KIT_OFFSET + KIT_BYTES <= STORE_RESERVED, "a v8 save is within the slot");

#define V5_PAT_BYTES    (sizeof(pattern_v5_t) * MAX_PATTERNS)
#define V5_SONG_OFFSET  (PAT_OFFSET + PAGE_ROUND(V5_PAT_BYTES))
#define V6_PAT_BYTES    (sizeof(pattern_v6_t) * MAX_PATTERNS)
#define V6_SONG_OFFSET  (PAT_OFFSET + PAGE_ROUND(V6_PAT_BYTES))
#define V6_KIT_OFFSET   (V6_SONG_OFFSET + PAGE_ROUND(sizeof(old_song_t)))

// ─── Header ────────────────────────────────────────────────────

#define MAGIC   0x52425448u     // 'RBTH'
#define VERSION 9u
#define V8_VERSION 8u
#define V7_VERSION 7u
#define V5_VERSION 5u
#define LEGACY_VERSION 4u

// Of versions 4 to 8, the rest of the page 0xFF. Version 9's starts with the same
// fields and goes on with the payload's length (u32), its note bars and its kit bars
// (u16 each); every other byte is zero.
typedef struct {
    uint32_t magic;
    uint8_t  version;
    uint8_t  _reserved[3];
    uint32_t checksum;
    uint8_t  _pad[FLASH_PAGE - 12u];
} store_header_t;

_Static_assert(sizeof(store_header_t) == FLASH_PAGE,
               "store_header_t must be exactly one flash page");

// ─── Values a save may hold ────────────────────────────────────
// The same rules for the project in RAM before a save and for every version of
// a save before a load.

#ifndef MOCK_HARDWARE
static uint32_t crc32_update(uint32_t crc, const void *data, size_t length) {
    const uint8_t *bytes = data;
    for (size_t i = 0; i < length; i++) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return crc;
}

// The fields as numbers: a record in flash may hold anything.
static bool track_valid(unsigned track, unsigned type, unsigned channel, unsigned drum_note,
                        unsigned output, unsigned cv, unsigned gate, unsigned muted) {
    const bool type_ok = type == TRACK_TYPE_SYNTH || type == TRACK_TYPE_DRUM ||
                         (type == TRACK_TYPE_KIT && track < KIT_TRACK_SLOTS);
    return type_ok && channel <= 15 && drum_note <= 127 && output <= OUTPUT_BOTH &&
           cv < NUM_CV_CHANNELS && gate >= 10 && gate <= 100 && muted <= 1;
}

// The conditions this firmware knows: only "always" so far.
static bool cond_valid(uint8_t cond) {
    return cond == 0;
}

static bool step_valid(uint8_t note, uint8_t velocity, uint8_t flags, uint8_t cond) {
    return note <= 127 && velocity <= 127 && (flags & 0xF0u) == 0 && cond_valid(cond);
}

// AC is 0 or 1; bits 24-31 hold the condition.
static bool kit_word_valid(uint32_t word) {
    return (word & 3u) <= 1u && cond_valid((uint8_t)(word >> 24));
}

static bool too_many_kits(track_mask_t kits) {
    return __builtin_popcountll(kits) > MAX_KIT_TRACKS;
}

static bool kits_valid(const kit_config_t *kits, uint8_t count) {
    for (uint8_t t = 0; t < count; t++) if (!kit_config_valid(&kits[t])) return false;
    return true;
}

static bool song_end_valid(unsigned length, unsigned rows, unsigned end_mode, const char *name) {
    return length <= rows && (end_mode == SONG_END_LOOP || end_mode == SONG_END_STOP) &&
           name[8] == '\0';
}

static bool row_valid(const uint8_t *locations, uint8_t tracks) {
    for (uint8_t t = 0; t < tracks; t++) if (locations[t] >= MAX_PATTERNS) return false;
    return true;
}

// ─── Version 9: writing ────────────────────────────────────────

static void put16(uint8_t *to, uint16_t v) {
    to[0] = (uint8_t)v;
    to[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *to, uint32_t v) {
    put16(to, (uint16_t)v);
    put16(to + 2, (uint16_t)(v >> 16));
}
static uint16_t get16(const uint8_t *from) {
    return (uint16_t)(from[0] | from[1] << 8);
}
static uint32_t get32(const uint8_t *from) {
    return get16(from) | (uint32_t)get16(from + 2) << 16;
}

// Tracks 8g to 8g + 7 take the 5 bytes from 5g on: a stream of 5-bit locations,
// low bits first. Byte 40 is the repeats.
static void song_row_pack(uint8_t out[V9_ROW_BYTES], const song_entry_t *row) {
    uint32_t bits = 0;
    unsigned held = 0;
    uint8_t *to = out;
    for (uint8_t t = 0; t < NUM_TRACKS; t++) {
        bits |= (uint32_t)(row->pattern_index[t] & 31u) << held;
        held += 5;
        for (; held >= 8; held -= 8, bits >>= 8) *to++ = (uint8_t)bits;
    }
    *to = row->repeats;
}

static void song_row_unpack(song_entry_t *row, const uint8_t in[V9_ROW_BYTES]) {
    memset(row, 0, sizeof(*row));
    uint32_t bits = 0;
    unsigned held = 0;
    const uint8_t *from = in;
    for (uint8_t t = 0; t < NUM_TRACKS; t++) {
        if (held < 5) {
            bits |= (uint32_t)*from++ << held;
            held += 8;
        }
        row->pattern_index[t] = bits & 31u;
        bits >>= 5;
        held -= 5;
    }
    row->repeats = *from;
}

// Takes whole pages of a save at their offsets in the slot.
typedef void (*page_sink_t)(uint32_t offset, const uint8_t page[FLASH_PAGE], void *ctx);

typedef struct {
    page_sink_t sink;
    void       *ctx;
    uint32_t    at;                     // offset of the next byte
    uint32_t    crc;
    uint8_t     page[FLASH_PAGE];
} page_writer_t;

static void write_bytes(page_writer_t *w, const uint8_t *bytes, size_t length) {
    w->crc = crc32_update(w->crc, bytes, length);
    while (length--) {
        w->page[w->at++ % FLASH_PAGE] = *bytes++;
        if (w->at % FLASH_PAGE == 0) w->sink(w->at - FLASH_PAGE, w->page, w->ctx);
    }
}

static void write_name(page_writer_t *w, const char *name) {
    uint8_t out[V9_NAME_BYTES] = {0};
    for (uint8_t i = 0; i < V9_NAME_BYTES - 1 && name[i]; i++) out[i] = (uint8_t)name[i];
    write_bytes(w, out, sizeof(out));
}

static uint16_t write_bars(page_writer_t *w, const clip_store_t *store, uint8_t location,
                           uint8_t track, clip_layer_t layer) {
    uint16_t written = 0;
    uint32_t mask = clip_bar_mask(store, location, track, layer);
    for (uint8_t bar = 0; mask; bar++, mask >>= 1) {
        if (!(mask & 1u)) continue;
        const step_t *steps = clip_bar_steps(store, location, track, bar);
        const uint32_t *words = clip_bar_kit(store, location, track, bar);
        for (uint8_t i = 0; i < STEPS_PER_BAR; i++) {
            uint8_t out[4] = {steps[i].note, steps[i].velocity, steps[i].flags, steps[i].cond};
            if (layer == CLIP_KIT) put32(out, words[i]);
            write_bytes(w, out, sizeof(out));
        }
        written++;
    }
    return written;
}

// The whole save, a page at a time in rising order and the header page last: a save
// cut short has no header. Nothing is copied first: the caller has stopped playback,
// and Core 0, which is here, makes every edit.
static void v9_serialize(const sequencer_state_t *seq, page_sink_t sink, void *ctx) {
    static page_writer_t w;             // too large for Core 0's stack
    w = (page_writer_t){.sink = sink, .ctx = ctx, .at = V9_LOCS, .crc = UINT32_MAX};
    const clip_store_t *store = &seq->store;
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        const location_t *l = &store->locations[loc];
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            const track_config_t *tc = &l->tracks[t];
            const uint8_t out[V9_TRACK_BYTES] = {
                (uint8_t)tc->type, tc->midi_channel, tc->drum_note, (uint8_t)tc->output_mode,
                tc->cv_channel, tc->gate_length_pct, tc->muted,
            };
            write_bytes(&w, out, sizeof(out));
        }
        write_bytes(&w, &l->swing, 1);
        write_name(&w, l->name);
    }
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            const clip_t *clip = &store->clips[loc][t];
            uint8_t out[V9_CLIP_BYTES] = {0};
            put16(out, clip->length);
            out[2] = clip->end;
            out[3] = clip->plays;
            out[4] = clip->target;
            put32(out + 5, clip_bar_mask(store, loc, t, CLIP_NOTES));
            write_bytes(&w, out, sizeof(out));      // the last 4: no extension bars
        }
    }
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        for (uint8_t t = 0; t < KIT_TRACK_SLOTS; t++) {
            uint8_t out[4];
            put32(out, clip_bar_mask(store, loc, t, CLIP_KIT));
            write_bytes(&w, out, sizeof(out));
        }
    }
    for (uint16_t i = 0; i < MAX_SONG_ENTRIES; i++) {
        uint8_t out[V9_ROW_BYTES] = {0};
        if (i < seq->song.length) song_row_pack(out, &seq->song.entries[i]);
        write_bytes(&w, out, sizeof(out));
    }
    uint8_t end[3];
    put16(end, seq->song.length);
    end[2] = (uint8_t)seq->song.end_mode;
    write_bytes(&w, end, sizeof(end));
    write_name(&w, seq->song.name);
    for (uint8_t t = 0; t < NUM_TRACKS; t++) {
        const kit_config_t *kit = &seq->kit_config[t];
        const uint8_t levels[4] = {kit->vel_normal, kit->vel_accent, kit->vel_max, kit->flam_pulses};
        write_bytes(&w, kit->note, KIT_VOICES);
        write_bytes(&w, levels, sizeof(levels));
    }
    uint16_t note_bars = 0, kit_bars = 0;
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        for (uint8_t t = 0; t < NUM_TRACKS; t++) note_bars += write_bars(&w, store, loc, t, CLIP_NOTES);
    }
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        for (uint8_t t = 0; t < KIT_TRACK_SLOTS; t++) kit_bars += write_bars(&w, store, loc, t, CLIP_KIT);
    }
    const uint32_t used = w.at % FLASH_PAGE;
    if (used) {
        memset(w.page + used, 0xff, FLASH_PAGE - used);     // erased, past the payload
        sink(w.at - used, w.page, ctx);
    }
    memset(w.page, 0, sizeof(w.page));
    put32(w.page, MAGIC);
    w.page[4] = VERSION;
    put32(w.page + 8, ~w.crc);
    put32(w.page + 12, w.at - HDR_SIZE);
    put16(w.page + 16, note_bars);
    put16(w.page + 18, kit_bars);
    sink(0, w.page, ctx);
}

// Whether a load would take the project in RAM: a save of anything else is refused
// before the flash is touched.
static bool project_valid(const sequencer_state_t *seq) {
    const clip_store_t *store = &seq->store;
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        const location_t *l = &store->locations[loc];
        if (l->swing > 99 || l->name[8]) return false;
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            const track_config_t *tc = &l->tracks[t];
            const clip_t *clip = &store->clips[loc][t];
            uint8_t muted;
            memcpy(&muted, &tc->muted, sizeof(muted));
            if (!track_valid(t, tc->type, tc->midi_channel, tc->drum_note, tc->output_mode,
                             tc->cv_channel, tc->gate_length_pct, muted)) return false;
            if (clip->length < 1 || clip->length > MAX_CLIP_STEPS || clip->end >= CLIP_END_COUNT ||
                clip->plays < 1 || clip->plays > CLIP_PLAYS_MAX || clip->target >= MAX_PATTERNS ||
                clip->reserved) return false;
            const uint32_t stored = clip_bar_mask(store, loc, t, CLIP_NOTES) |
                                    clip_bar_mask(store, loc, t, CLIP_KIT);
            for (uint8_t bar = 0; stored >> bar; bar++) {
                const step_t *steps = clip_bar_steps(store, loc, t, bar);
                const uint32_t *words = clip_bar_kit(store, loc, t, bar);
                for (uint8_t i = 0; i < STEPS_PER_BAR; i++) {
                    if (!step_valid(steps[i].note, steps[i].velocity, steps[i].flags, steps[i].cond) ||
                        !kit_word_valid(words[i])) return false;
                }
                if (bar == CLIP_BARS - 1) break;    // a shift by 32 is undefined
            }
        }
    }
    const song_t *song = &seq->song;
    if (!song_end_valid(song->length, MAX_SONG_ENTRIES, song->end_mode, song->name)) return false;
    for (uint16_t i = 0; i < song->length; i++) {
        if (!row_valid(song->entries[i].pattern_index, NUM_TRACKS)) return false;
    }
    return !too_many_kits(kit_track_mask(store->locations, MAX_PATTERNS)) &&
           kits_valid(seq->kit_config, NUM_TRACKS);
}

// ─── Version 9: reading ────────────────────────────────────────

static const uint8_t *v9_clip(const uint8_t *image, uint8_t loc, uint8_t track) {
    return image + V9_CLIPS + (loc * (uint32_t)NUM_TRACKS + track) * V9_CLIP_BYTES;
}
static const uint8_t *v9_kit_mask(const uint8_t *image, uint8_t loc, uint8_t track) {
    return image + V9_KIT_MASKS + (loc * (uint32_t)KIT_TRACK_SLOTS + track) * 4u;
}

static bool all_zero(const uint8_t *bytes, size_t length) {
    while (length--) if (*bytes++) return false;
    return true;
}

// The blocks a load takes for a layer: its bars, and a table when one is past bar 0.
static unsigned mask_blocks(uint32_t mask) {
    return (unsigned)__builtin_popcount(mask) + (mask >> 1 != 0);
}

// Whether `image`, a slot of `size` bytes, holds a whole version 9 save. When it does,
// *blocks is what the clip store needs for it, which may be more than there are.
static bool v9_validate(const uint8_t *image, size_t size, unsigned *blocks) {
    if (get32(image) != MAGIC || image[4] != VERSION || !all_zero(image + 5, 3) ||
        !all_zero(image + 20, HDR_SIZE - 20)) return false;
    const uint32_t bars = (uint32_t)get16(image + 16) + get16(image + 18);
    const uint32_t end = V9_BARS + bars * V9_BAR_BYTES;
    if (end > size || get32(image + 12) != end - HDR_SIZE) return false;
    if (get32(image + 8) != ~crc32_update(UINT32_MAX, image + HDR_SIZE, end - HDR_SIZE)) return false;

    track_mask_t kits = 0;
    unsigned note_bars = 0, kit_bars = 0;
    *blocks = 0;
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        const uint8_t *l = image + V9_LOCS + loc * V9_LOC_BYTES;
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            const uint8_t *f = l + t * V9_TRACK_BYTES;
            if (!track_valid(t, f[0], f[1], f[2], f[3], f[4], f[5], f[6])) return false;
            if (f[0] == TRACK_TYPE_KIT) kits |= TRACK_BIT(t);
            const uint8_t *clip = v9_clip(image, loc, t);
            const uint16_t length = get16(clip);
            if (length < 1 || length > MAX_CLIP_STEPS || clip[2] >= CLIP_END_COUNT ||
                clip[3] < 1 || clip[3] > CLIP_PLAYS_MAX || clip[4] >= MAX_PATTERNS ||
                get32(clip + 9)) return false;
            const uint32_t notes = get32(clip + 5);
            note_bars += (unsigned)__builtin_popcount(notes);
            *blocks += mask_blocks(notes);
            if (t >= KIT_TRACK_SLOTS) continue;
            const uint32_t words = get32(v9_kit_mask(image, loc, t));
            kit_bars += (unsigned)__builtin_popcount(words);
            *blocks += mask_blocks(words);
        }
        const uint8_t *swing = l + NUM_TRACKS * V9_TRACK_BYTES;
        if (swing[0] > 99 || swing[V9_NAME_BYTES]) return false;
    }
    if (note_bars != get16(image + 16) || kit_bars != get16(image + 18) || too_many_kits(kits)) return false;

    const uint8_t *trailer = image + V9_SONG_END;
    const uint16_t rows = get16(trailer);
    if (!song_end_valid(rows, MAX_SONG_ENTRIES, trailer[2], (const char *)trailer + 3)) return false;
    // A packed location is always one of the 32.
    if (!all_zero(image + V9_SONG + rows * V9_ROW_BYTES, (MAX_SONG_ENTRIES - rows) * V9_ROW_BYTES)) return false;
    for (uint8_t t = 0; t < NUM_TRACKS; t++) {
        kit_config_t kit;
        memcpy(&kit, image + V9_KITS + t * V9_KIT_BYTES, sizeof(kit));
        if (!kit_config_valid(&kit)) return false;
    }
    const uint8_t *step = image + V9_BARS;
    for (uint32_t i = 0; i < note_bars * STEPS_PER_BAR; i++, step += 4) {
        if (!step_valid(step[0], step[1], step[2], step[3])) return false;
    }
    for (uint32_t i = 0; i < kit_bars * STEPS_PER_BAR; i++, step += 4) {
        if (!kit_word_valid(get32(step))) return false;
    }
    return true;
}
_Static_assert(sizeof(kit_config_t) == V9_KIT_BYTES && offsetof(kit_config_t, vel_normal) == KIT_VOICES,
               "kit settings are saved as they are in memory");

// Reads a layer's bars from `from` into an empty clip; returns the next bar's place.
static const uint8_t *v9_load_bars(clip_store_t *store, uint8_t loc, uint8_t track,
                                   clip_layer_t layer, uint32_t mask, const uint8_t *from) {
    for (uint8_t bar = 0; mask; bar++, mask >>= 1) {
        if (!(mask & 1u)) continue;
        uint32_t words[STEPS_PER_BAR];
        for (uint8_t i = 0; i < STEPS_PER_BAR; i++, from += 4) {
            const step_t step = {from[0], from[1], from[2], from[3]};
            if (layer == CLIP_NOTES) memcpy(&words[i], &step, sizeof(step));
            else words[i] = get32(from);
        }
        clip_set_bar(store, loc, track, layer, bar, words);
    }
    return from;
}

// Every load below replaces the whole project of the stopped sequencer from an image
// that is valid and fits. The timer reads neither steps nor settings while stopped,
// and nothing can start it (sequencer_storage_begin()), so only the store's own
// changes take the lock, a bar at a time.
static void v9_load(const uint8_t *image, sequencer_state_t *seq) {
    clip_store_t *store = &seq->store;
    clip_store_init(store);
    const uint8_t *from = image + V9_BARS;
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        location_t *l = &store->locations[loc];
        const uint8_t *f = image + V9_LOCS + loc * V9_LOC_BYTES;
        for (uint8_t t = 0; t < NUM_TRACKS; t++, f += V9_TRACK_BYTES) {
            l->tracks[t] = (track_config_t){
                .type = (track_type_t)f[0], .midi_channel = f[1], .drum_note = f[2],
                .output_mode = (output_mode_t)f[3], .cv_channel = f[4], .gate_length_pct = f[5],
                .muted = f[6] != 0,
            };
            const uint8_t *saved = v9_clip(image, loc, t);
            clip_t *clip = &store->clips[loc][t];
            clip->length = get16(saved);
            clip->end = saved[2];
            clip->plays = saved[3];
            clip->target = saved[4];
            from = v9_load_bars(store, loc, t, CLIP_NOTES, get32(saved + 5), from);
        }
        l->swing = f[0];
        memcpy(l->name, f + 1, sizeof(l->name));
    }
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        for (uint8_t t = 0; t < KIT_TRACK_SLOTS; t++) {
            from = v9_load_bars(store, loc, t, CLIP_KIT, get32(v9_kit_mask(image, loc, t)), from);
        }
    }
    const uint8_t *trailer = image + V9_SONG_END;
    memset(&seq->song, 0, sizeof(seq->song));
    seq->song.length = get16(trailer);
    seq->song.end_mode = (song_end_mode_t)trailer[2];
    memcpy(seq->song.name, trailer + 3, sizeof(seq->song.name));
    for (uint16_t i = 0; i < seq->song.length; i++) {
        song_row_unpack(&seq->song.entries[i], image + V9_SONG + i * V9_ROW_BYTES);
    }
    memcpy(seq->kit_config, image + V9_KITS, sizeof(seq->kit_config));
}

// ─── Versions 4 to 8 ───────────────────────────────────────────

static uint32_t checksum_of(const void *patterns, size_t pattern_bytes, const void *song,
                            size_t song_bytes, const void *kits, size_t kit_bytes) {
    uint32_t crc = crc32_update(UINT32_MAX, patterns, pattern_bytes);
    crc = crc32_update(crc, song, song_bytes);
    return ~crc32_update(crc, kits, kit_bytes);
}

static bool old_clips_valid(const step_v3_t steps[][OLD_STEPS], const track_config_v7_t *tracks,
                            const uint8_t *lengths, uint8_t count, uint8_t length,
                            uint8_t swing, const char name[9], bool allow_kit) {
    if (!length || length > OLD_STEPS || swing > 99 || name[8]) return false;
    for (uint8_t track = 0; track < count; track++) {
        const track_config_v7_t *tc = &tracks[track];
        uint8_t muted;
        memcpy(&muted, &tc->muted, sizeof(muted));
        if (lengths[track] > OLD_STEPS || (tc->type == TRACK_TYPE_KIT && !allow_kit) ||
            !track_valid(track, tc->type, tc->midi_channel, tc->drum_note, tc->output_mode,
                         tc->cv_channel, tc->gate_length_pct, muted)) return false;
        for (uint8_t step = 0; step < OLD_STEPS; step++) {
            const step_v3_t *s = &steps[track][step];
            if (!step_valid(s->note, s->velocity, s->flags, 0)) return false;
        }
    }
    return true;
}

static bool old_kit_steps_valid(const uint32_t words[OLD_TRACKS][OLD_STEPS]) {
    for (uint8_t t = 0; t < OLD_TRACKS; t++) {
        for (uint8_t step = 0; step < OLD_STEPS; step++) {
            if ((words[t][step] >> 24) || !kit_word_valid(words[t][step])) return false;
        }
    }
    return true;
}
_Static_assert(KIT_TRACK_SLOTS == OLD_TRACKS, "one kit layout in versions 6 to 8");

// A version 8 or 7 save: the same locations and kits, each its own song record.
static bool dense_image_valid(const uint8_t *base, uint8_t version) {
    const store_header_t *h = (const store_header_t *)base;
    if (h->magic != MAGIC || h->version != version) return false;
    const pattern_v7_t *patterns = (const pattern_v7_t *)(base + PAT_OFFSET);
    const uint8_t *record = base + SONG_OFFSET;
    const bool v8 = version == V8_VERSION;
    // The padding of a version 8 row is not checked (the CRC covers it).
    if (v8) {
        const song_v8_t *song = (const song_v8_t *)record;
        if (!song_end_valid(song->length, V8_SONG_ENTRIES, song->end_mode, song->name)) return false;
        for (uint16_t i = 0; i < song->length; i++) {
            if (!row_valid(song->entries[i].pattern_index, NUM_TRACKS)) return false;
        }
    } else {
        const song_v7_t *song = (const song_v7_t *)record;
        if (!song_end_valid(song->length, OLD_SONG_ENTRIES, song->end_mode, song->name)) return false;
        for (uint16_t i = 0; i < song->length; i++) {
            if (!row_valid(song->entries[i].pattern_index, NUM_TRACKS)) return false;
        }
    }
    track_mask_t kit_tracks = 0;
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        const pattern_v7_t *p = &patterns[i];
        if (!old_clips_valid(p->steps, p->tracks, p->track_length, NUM_TRACKS, p->length, p->swing,
                             p->name, true) || !old_kit_steps_valid(p->kit_steps)) return false;
        for (uint8_t t = 0; t < KIT_TRACK_SLOTS; t++) {
            if (p->tracks[t].type == TRACK_TYPE_KIT) kit_tracks |= TRACK_BIT(t);
        }
    }
    const kit_config_t *kits = (const kit_config_t *)(base + (v8 ? V8_KIT_OFFSET : V7_KIT_OFFSET));
    return !too_many_kits(kit_tracks) && kits_valid(kits, NUM_TRACKS) &&
           h->checksum == checksum_of(patterns, PAT_BYTES, record,
                                      v8 ? sizeof(song_v8_t) : sizeof(song_v7_t), kits, KIT_BYTES);
}

// Versions 4, 5 and 6, the eight-track firmware's.
static bool old_image_valid(const uint8_t *base) {
    const store_header_t *h = (const store_header_t *)base;
    if (h->magic != MAGIC || h->version < LEGACY_VERSION || h->version > 6) return false;
    const bool v6 = h->version == 6;
    const old_song_t *song = (const old_song_t *)(base + (v6 ? V6_SONG_OFFSET : V5_SONG_OFFSET));
    if (!song_end_valid(song->length, OLD_SONG_ENTRIES, song->end_mode, song->name)) return false;
    for (uint16_t i = 0; i < song->length; i++) {
        if (!row_valid(song->entries[i].pattern_index, OLD_TRACKS)) return false;
    }
    track_mask_t kit_tracks = 0;
    const size_t stride = v6 ? sizeof(pattern_v6_t) : sizeof(pattern_v5_t);
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        pattern_v5_t p;     // the v5 stride is odd with the RP2040 ABI
        const uint8_t *record = base + PAT_OFFSET + stride * i;
        memcpy(&p, record, sizeof(p));
        if (!old_clips_valid(p.steps, p.tracks, p.track_length, OLD_TRACKS, p.length, p.swing,
                             p.name, v6)) return false;
        if (v6 && !old_kit_steps_valid(((const pattern_v6_t *)record)->kit_steps)) return false;
        for (uint8_t t = 0; t < OLD_TRACKS; t++) {
            if (p.tracks[t].type == TRACK_TYPE_KIT) kit_tracks |= TRACK_BIT(t);
        }
    }
    if (h->version == LEGACY_VERSION) return true;      // it has no checksum
    const kit_config_t *kits = (const kit_config_t *)(base + V6_KIT_OFFSET);
    if (!v6) return h->checksum == checksum_of(base + PAT_OFFSET, V5_PAT_BYTES, song, sizeof(*song), NULL, 0);
    return !too_many_kits(kit_tracks) && kits_valid(kits, OLD_TRACKS) &&
           h->checksum == checksum_of(base + PAT_OFFSET, V6_PAT_BYTES, song, sizeof(*song), kits,
                                      OLD_TRACKS * sizeof(*kits));
}

// The blocks a version 8 or 7 save needs: one for each clip layer that is not empty.
static unsigned dense_blocks(const uint8_t *base) {
    const pattern_v7_t *patterns = (const pattern_v7_t *)(base + PAT_OFFSET);
    unsigned blocks = 0;
    for (uint8_t i = 0; i < MAX_PATTERNS; i++) {
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            blocks += !all_zero((const uint8_t *)patterns[i].steps[t], sizeof(patterns[i].steps[t]));
        }
        for (uint8_t t = 0; t < KIT_TRACK_SLOTS; t++) {
            blocks += !all_zero((const uint8_t *)patterns[i].kit_steps[t], sizeof(patterns[i].kit_steps[t]));
        }
    }
    return blocks;
}

// One clip of 16 steps: its first bar, the steps past its length with it; it loops.
// A length of 0 stood for the location's. kit NULL: no kit steps.
static void load_old_clip(clip_store_t *store, uint8_t loc, uint8_t track,
                          const track_config_v7_t *tc, const step_v3_t steps[OLD_STEPS],
                          const uint32_t *kit, uint8_t length, uint8_t location_length) {
    store->locations[loc].tracks[track] = (track_config_t){
        .type = tc->type, .midi_channel = tc->midi_channel, .drum_note = tc->drum_note,
        .output_mode = tc->output_mode, .cv_channel = tc->cv_channel,
        .gate_length_pct = tc->gate_length_pct, .muted = tc->muted,
    };
    store->clips[loc][track].length = length ? length : location_length;
    uint32_t words[STEPS_PER_BAR];
    for (uint8_t i = 0; i < OLD_STEPS; i++) {
        const step_t step = {steps[i].note, steps[i].velocity, steps[i].flags, 0};
        memcpy(&words[i], &step, sizeof(step));
    }
    clip_set_bar(store, loc, track, CLIP_NOTES, 0, words);
    if (kit) clip_set_bar(store, loc, track, CLIP_KIT, 0, kit);
}
_Static_assert(OLD_STEPS == STEPS_PER_BAR, "an old clip is one bar");

static void load_song_end(song_t *song, uint16_t length, song_end_mode_t end_mode, const char *name) {
    memset(song, 0, sizeof(*song));
    song->length = length;
    song->end_mode = end_mode;
    memcpy(song->name, name, sizeof(song->name));
}

static void load_song_row(song_entry_t *row, const uint8_t *locations, uint8_t tracks, uint8_t repeats) {
    memcpy(row->pattern_index, locations, tracks);
    row->repeats = repeats;
}

static void dense_load(const uint8_t *base, uint8_t version, sequencer_state_t *seq) {
    clip_store_t *store = &seq->store;
    clip_store_init(store);
    const pattern_v7_t *patterns = (const pattern_v7_t *)(base + PAT_OFFSET);
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        const pattern_v7_t *p = &patterns[loc];
        for (uint8_t t = 0; t < NUM_TRACKS; t++) {
            load_old_clip(store, loc, t, &p->tracks[t], p->steps[t],
                          t < KIT_TRACK_SLOTS ? p->kit_steps[t] : NULL, p->track_length[t], p->length);
        }
        store->locations[loc].swing = p->swing;
        memcpy(store->locations[loc].name, p->name, sizeof(p->name));
    }
    if (version == V8_VERSION) {
        const song_v8_t *song = (const song_v8_t *)(base + SONG_OFFSET);
        load_song_end(&seq->song, song->length, song->end_mode, song->name);
        for (uint16_t i = 0; i < song->length; i++) {
            load_song_row(&seq->song.entries[i], song->entries[i].pattern_index, NUM_TRACKS,
                          song->entries[i].repeats);
        }
        memcpy(seq->kit_config, base + V8_KIT_OFFSET, KIT_BYTES);
    } else {
        const song_v7_t *song = (const song_v7_t *)(base + SONG_OFFSET);
        load_song_end(&seq->song, song->length, song->end_mode, song->name);
        for (uint16_t i = 0; i < song->length; i++) {
            load_song_row(&seq->song.entries[i], song->entries[i].pattern_index, NUM_TRACKS,
                          song->entries[i].repeats);
        }
        memcpy(seq->kit_config, base + V7_KIT_OFFSET, KIT_BYTES);
    }
}

// Tracks 9-64 come back as at power-up.
static void old_load(const uint8_t *old) {
    const bool v6 = ((const store_header_t *)old)->version == 6;
    clip_store_t *store = &g_seq.store;
    patterns_init();
    for (uint8_t loc = 0; loc < MAX_PATTERNS; loc++) {
        const uint8_t *src = old + PAT_OFFSET + loc * (v6 ? sizeof(pattern_v6_t) : sizeof(pattern_v5_t));
        pattern_v5_t p;
        memcpy(&p, src, sizeof(p));
        for (uint8_t t = 0; t < OLD_TRACKS; t++) {
            load_old_clip(store, loc, t, &p.tracks[t], p.steps[t],
                          v6 ? ((const pattern_v6_t *)src)->kit_steps[t] : NULL,
                          p.track_length[t], p.length);
        }
        store->locations[loc].swing = p.swing;
        memcpy(store->locations[loc].name, p.name, sizeof(p.name));
    }
    const old_song_t *song = (const old_song_t *)(old + (v6 ? V6_SONG_OFFSET : V5_SONG_OFFSET));
    load_song_end(&g_seq.song, song->length, song->end_mode, song->name);
    for (uint16_t i = 0; i < song->length; i++) {
        load_song_row(&g_seq.song.entries[i], song->entries[i].pattern_index, OLD_TRACKS,
                      song->entries[i].repeats);
    }
    for (uint8_t t = 0; t < NUM_TRACKS; t++) kit_config_defaults(&g_seq.kit_config[t]);
    if (v6) memcpy(g_seq.kit_config, old + V6_KIT_OFFSET, OLD_TRACKS * sizeof(kit_config_t));
}

// ─── The slots ─────────────────────────────────────────────────

typedef enum { IMAGE_NONE, IMAGE_V9, IMAGE_V8, IMAGE_V7, IMAGE_OLD } image_kind_t;

// The save a load takes. *blocks: the blocks it needs, 0 for the eight-track save,
// whose at most 512 clip layers always fit.
static image_kind_t find_image(unsigned *blocks) {
    const uint8_t *base = (const uint8_t *)(XIP_BASE + STORE_OFFSET);
    *blocks = 0;
    if (v9_validate(base, STORE_RESERVED, blocks)) return IMAGE_V9;
    for (uint8_t version = V8_VERSION; version >= V7_VERSION; version--) {
        if (!dense_image_valid(base, version)) continue;
        *blocks = dense_blocks(base);
        return version == V8_VERSION ? IMAGE_V8 : IMAGE_V7;
    }
    *blocks = 0;
    return old_image_valid((const uint8_t *)(XIP_BASE + OLD_STORE)) ? IMAGE_OLD : IMAGE_NONE;
}

// Panel keys, step buttons and encoder buttons held or changed during the
// stall must not fire afterwards.
static void resync_inputs(void) {
    panel_input_resync();
    mcp23017_resync();
    encoder_resync();
}

static void program_page(uint32_t offset, const uint8_t page[FLASH_PAGE], void *ctx) {
    (void)ctx;
    flash_range_program(STORE_OFFSET + offset, page, FLASH_PAGE);
}
#endif

bool flash_storage_is_valid(void) {
#ifndef MOCK_HARDWARE
    unsigned blocks;
    return find_image(&blocks) != IMAGE_NONE && blocks <= POOL_BLOCKS;
#else
    return false;
#endif
}

// Storage and transport commands are issued by Core 0. Core 1 can stop playback;
// sequencer_storage_begin() keeps the external clock from starting it while a
// save or load runs, and refuses unless stopped and not armed.
static bool save_stopped(void) {
    if (g_seq.transport.state != TRANSPORT_STOPPED) return false;
#ifndef MOCK_HARDWARE
    if (!project_valid(&g_seq)) return false;

    // Pause Core 1 so it won't execute from flash during the write
    // Finish any Stop/Note Off bytes before UART interrupts are suspended.
    midi_wait_output_idle();
    multicore_lockout_start_blocking();
    // Until Core 1 was parked, its timer ISR could still queue an overflow
    // panic. Send that too while the UART interrupt can still run.
    midi_wait_output_idle();
    uint32_t ints = save_and_disable_interrupts();

    flash_range_erase(STORE_OFFSET, STORE_ERASE);
    v9_serialize(&g_seq, program_page, NULL);

    restore_interrupts(ints);
    multicore_lockout_end_blocking();
    // Whether or not the new save validates.
    resync_inputs();
    // The save just written: an eight-track save next to it is no success.
    unsigned blocks;
    return v9_validate((const uint8_t *)(XIP_BASE + STORE_OFFSET), STORE_RESERVED, &blocks);
#else
    return false;
#endif
}

static flash_load_t load_stopped(void) {
    if (g_seq.transport.state != TRANSPORT_STOPPED) return FLASH_LOAD_FAILED;
#ifndef MOCK_HARDWARE
    const uint8_t *base = (const uint8_t *)(XIP_BASE + STORE_OFFSET);
    unsigned blocks;
    const image_kind_t kind = find_image(&blocks);
    if (kind == IMAGE_NONE) return FLASH_LOAD_FAILED;
    if (blocks > POOL_BLOCKS) return FLASH_LOAD_POOL_FULL;
    midi_wait_output_idle();
    switch (kind) {
    case IMAGE_V9: v9_load(base, &g_seq); break;
    case IMAGE_V8: dense_load(base, V8_VERSION, &g_seq); break;
    case IMAGE_V7: dense_load(base, V7_VERSION, &g_seq); break;
    default:       old_load((const uint8_t *)(XIP_BASE + OLD_STORE)); break;
    }
    for (uint8_t pattern = 0; pattern < MAX_PATTERNS; pattern++) {
        for (uint8_t track = 0; track < NUM_TRACKS; track++) {
            sequencer_refresh_track_playback(track, pattern);
        }
    }
    transport_song_loaded();
    resync_inputs();
    return kind == IMAGE_OLD ? FLASH_LOAD_OLD_SAVE : FLASH_LOAD_OK;
#else
    return FLASH_LOAD_FAILED;
#endif
}

bool flash_storage_save(void) {
    if (!sequencer_storage_begin()) return false;
    bool saved = save_stopped();
    sequencer_storage_end();
    return saved;
}

flash_load_t flash_storage_load(void) {
    if (!sequencer_storage_begin()) return FLASH_LOAD_FAILED;
    flash_load_t loaded = load_stopped();
    sequencer_storage_end();
    return loaded;
}
